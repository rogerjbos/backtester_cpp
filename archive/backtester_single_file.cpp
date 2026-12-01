// ============================================================================
//  backtester.cpp — Stage 1: a C++ port of the Rust backtester's core
//
//  A single self-contained file (no dependencies) that mirrors the design of
//  github.com/rogerjbos/backtester (src/lib.rs):
//
//    Rust                                   C++ (this file)
//    -----------------------------------    --------------------------------
//    polars::DataFrame                      Frame — a struct of column vectors
//    BuySell { Vec<i32>, Vec<i32> }         BuySell { vector<int>, vector<int> }
//    SignalFunctionWithParam (fn pointer)   SignalFn — a plain function pointer
//    strategy_config.rs registry            std::vector<Strategy> STRATEGIES
//    backtest_performance()                 backtest_performance()  (§5)
//    compute_metrics()                      compute_metrics()       (§5)
//
//  WHAT IS IN STAGE 1
//    - CSV loader for the Rust price-file format:
//        Date,Ticker,Universe,Open,High,Low,Close,Volume   (header, that order
//        in the Rust schema; this loader matches columns by header name and
//        groups rows by Ticker, one Frame per ticker)
//    - One strategy: sma200_structure (§4), a line-for-line port of the Rust
//      version in trend_following.rs
//    - The engine: BOTH accounting approaches, exactly as in lib.rs
//        Approach 1  — the next signal of either kind closes the trade
//        Approach 2  — "_se": only the opposing signal closes; repeat signals
//                      while in a position are ignored
//      Entries/exits are priced at the OPEN of the signal bar, which is why
//      strategies write their signals to bar i + 1.
//    - A built-in synthetic demo (no arguments) so it runs out of the box.
//
//  FIDELITY NOTES — quirks of the Rust engine, mirrored deliberately so the
//  numbers match. Do not "fix" these without changing both implementations:
//    - Results are per-bar P&L in PRICE POINTS, not returns.
//    - Sharpe/Sortino are computed over the whole per-bar result array,
//      zeros included (sample std-dev, x sqrt(252)).
//    - max_drawdown is the peak-to-trough of the per-bar RESULT array,
//      not of a cumulative equity curve. Calmar = mean(result)/max_drawdown.
//    - profit_per_trade divides GROSS PROFIT (not net) by the trade count.
//    - In Approach 1, if two entries close on the same bar, the later
//      entry's result overwrites the earlier one (assignment, not +=).
//
//  NOT IN STAGE 1: the other ~137 strategies, the sized portfolio backtest,
//  preprocess()'s rolling columns, parallelism, and the ClickHouse score
//  INSERT path (the ClickHouse READ path is §8, below).
//
//  BUILD (Mac, matches your C++23 setup):
//    clang++ -O2 -std=c++23 -Wall -Wextra -o backtester backtester.cpp
//  RUN:
//    ./backtester                  synthetic demo
//    ./backtester prices.csv       backtest a price file (one Frame per ticker)
//    ./backtester --write-demo     write the synthetic series to demo_prices.csv
//
//  CLICKHOUSE (§8, optional): the same file built with -DWITH_CLICKHOUSE and
//  linked against the official clickhouse-cpp library gains a mode that
//  mirrors the Rust write_price_file() read path — universe tickers and the
//  price query run against the server and stream straight into Frames, no
//  CSV in between. Build both binaries with the CMakeLists.txt alongside:
//    cmake -B build -S . && cmake --build build -j
//    PG=<password> ./build/backtester_ch --ch-universe LC1 [--host ace|mini]
//  The password comes from the PG environment variable, exactly as in the
//  Rust code. NOTE: clickhouse-cpp speaks the NATIVE protocol (port 9000),
//  where the Rust clickhouse-rs client uses HTTP (port 8123) — same servers,
//  different door.
// ============================================================================

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifdef WITH_CLICKHOUSE
// Included here, at global scope — never include a header inside a
// namespace: every declaration in it (and in everything it includes)
// would be nested into that namespace, and the build explodes.
#include <clickhouse/client.h>
#endif

namespace {

const double NAN_D = std::numeric_limits<double>::quiet_NaN();

// ---------------------------------------------------------------------------
// §1  Frame — the mini-DataFrame.
//
// Rust strategies receive a polars DataFrame and pull columns by name:
//     df.column("Close").unwrap().f64().unwrap()
// Here the columns are simply public member vectors. All columns in a Frame
// have the same length; size() is the row count (Rust: df.height()).
// ---------------------------------------------------------------------------
struct Frame {
    std::string ticker;
    std::string universe;
    std::vector<std::string> date;
    std::vector<double> open, high, low, close, volume;

    std::size_t size() const { return close.size(); }
};

// BuySell — identical to the Rust struct: 1 in buy marks a buy signal bar,
// -1 in sell marks a sell signal bar, 0 elsewhere.
struct BuySell {
    std::vector<int> buy;
    std::vector<int> sell;
};

// The strategy signature, Rust: fn(DataFrame, f64) -> BuySell.
// In C++ a function name decays to this pointer type automatically — no
// per-function "fn item" types and no cast needed at registration time.
using SignalFn = BuySell (*)(const Frame& df, double param);

struct Strategy {
    const char* name;
    SignalFn func;
    double param;
};

// ---------------------------------------------------------------------------
// §2  CSV loading.
//
// The Rust read_price_file() fixes the schema Date,Ticker,Universe,Open,
// High,Low,Close,Volume. This loader reads the header, matches columns by
// name (so column order does not matter), and groups rows by Ticker in
// first-appearance order — the Rust runner likewise backtests one ticker
// frame at a time. Empty numeric fields become NaN, as in polars.
// ---------------------------------------------------------------------------
std::string trim(const std::string& s) {
    const auto b = s.find_first_not_of(" \t\r\n\"");
    if (b == std::string::npos) return "";
    const auto e = s.find_last_not_of(" \t\r\n\"");
    return s.substr(b, e - b + 1);
}

std::vector<std::string> split_csv(const std::string& line) {
    std::vector<std::string> out;
    std::stringstream ss(line);
    std::string cell;
    while (std::getline(ss, cell, ',')) out.push_back(cell);
    return out;
}

double parse_double(const std::string& s) {
    const std::string t = trim(s);
    if (t.empty()) return NAN_D;
    try {
        return std::stod(t);
    } catch (...) {
        return NAN_D;
    }
}

std::vector<Frame> load_price_csv(const std::string& path) {
    std::ifstream in(path);
    if (!in) {
        std::fprintf(stderr, "cannot open %s\n", path.c_str());
        std::exit(1);
    }
    std::string line;
    if (!std::getline(in, line)) {
        std::fprintf(stderr, "%s is empty\n", path.c_str());
        std::exit(1);
    }
    const auto header = split_csv(line);
    std::map<std::string, std::size_t> col;
    for (std::size_t i = 0; i < header.size(); ++i) col[trim(header[i])] = i;
    for (const char* need : {"Open", "High", "Low", "Close"}) {
        if (!col.count(need)) {
            std::fprintf(stderr, "%s: missing required column %s\n", path.c_str(), need);
            std::exit(1);
        }
    }
    auto cell_of = [&](const std::vector<std::string>& cells, const char* name) -> std::string {
        const auto it = col.find(name);
        if (it == col.end() || it->second >= cells.size()) return "";
        return cells[it->second];
    };

    std::vector<Frame> frames;
    std::map<std::string, std::size_t> by_ticker;
    while (std::getline(in, line)) {
        if (trim(line).empty()) continue;
        const auto cells = split_csv(line);
        const std::string ticker = trim(cell_of(cells, "Ticker"));
        auto [it, inserted] = by_ticker.try_emplace(ticker, frames.size());
        if (inserted) {
            Frame f;
            f.ticker = ticker.empty() ? "UNKNOWN" : ticker;
            f.universe = trim(cell_of(cells, "Universe"));
            frames.push_back(std::move(f));
        }
        Frame& f = frames[it->second];
        f.date.push_back(trim(cell_of(cells, "Date")));
        f.open.push_back(parse_double(cell_of(cells, "Open")));
        f.high.push_back(parse_double(cell_of(cells, "High")));
        f.low.push_back(parse_double(cell_of(cells, "Low")));
        f.close.push_back(parse_double(cell_of(cells, "Close")));
        f.volume.push_back(parse_double(cell_of(cells, "Volume")));
    }
    return frames;
}

// ---------------------------------------------------------------------------
// §3  Synthetic demo data.
//
// A deterministic three-regime series built from turning points: an
// uptrend staircase (each swing high and low 8 points above the last), then
// a downtrend staircase (each 8 below), then up again — exactly the HH+HL /
// LH+LL patterns the structure logic reads. Legs are 35 bars, linearly
// interpolated. Dates are consecutive calendar days from 2023-01-02 — good
// enough for a smoke test, and --write-demo lets you feed the identical
// series to the Rust backtester for a parity check.
// ---------------------------------------------------------------------------
Frame make_demo_frame() {
    // Turning points as (bar, price): start at a low, alternate high/low.
    std::vector<std::pair<int, double>> tp;
    const int LEG = 35;
    int bar = 0;
    double low = 100.0;
    tp.emplace_back(bar, low);
    auto uptrend = [&](int cycles) {
        for (int k = 0; k < cycles; ++k) {
            bar += LEG; tp.emplace_back(bar, low + 12.0);  // higher high
            bar += LEG; low += 8.0; tp.emplace_back(bar, low);  // higher low
        }
    };
    auto downtrend = [&](int cycles) {
        double high = tp.back().second;
        for (int k = 0; k < cycles; ++k) {
            bar += LEG; tp.emplace_back(bar, high - 12.0);  // lower low
            bar += LEG; high -= 8.0; tp.emplace_back(bar, high);  // lower high
        }
        // Continue the next uptrend from the last low turning point.
        low = tp[tp.size() - 2].second;
    };
    uptrend(6);    // bars 0..420,    price 100 -> 152
    downtrend(5);  // bars 420..770,  price 152 -> ~104
    uptrend(5);    // bars 770..1120, rising again

    Frame f;
    f.ticker = "DEMO";
    f.universe = "Synthetic";
    const int n = bar;
    std::size_t seg = 0;
    double prev_close = 0.0;
    for (int i = 0; i <= n; ++i) {
        while (seg + 1 < tp.size() && tp[seg + 1].first <= i) ++seg;
        double c;
        if (seg + 1 >= tp.size()) {
            c = tp.back().second;
        } else {
            const auto [b0, p0] = tp[seg];
            const auto [b1, p1] = tp[seg + 1];
            c = p0 + (p1 - p0) * static_cast<double>(i - b0) / static_cast<double>(b1 - b0);
        }
        const double o = (i == 0) ? c : prev_close;
        prev_close = c;

        std::tm tm{};
        tm.tm_year = 2023 - 1900;
        tm.tm_mon = 0;
        tm.tm_mday = 2 + i;  // mktime normalises day overflow across months
        std::mktime(&tm);
        char buf[16];
        std::strftime(buf, sizeof buf, "%Y-%m-%d", &tm);

        f.date.emplace_back(buf);
        f.open.push_back(o);
        f.high.push_back(std::max(o, c) + 0.3);
        f.low.push_back(std::min(o, c) - 0.3);
        f.close.push_back(c);
        f.volume.push_back(1'000'000.0);
    }
    return f;
}

void write_demo_csv(const std::string& path) {
    const Frame f = make_demo_frame();
    std::ofstream out(path);
    out << std::setprecision(10);
    out << "Date,Ticker,Universe,Open,High,Low,Close,Volume\n";
    for (std::size_t i = 0; i < f.size(); ++i) {
        out << f.date[i] << ',' << f.ticker << ',' << f.universe << ','
            << f.open[i] << ',' << f.high[i] << ',' << f.low[i] << ','
            << f.close[i] << ',' << f.volume[i] << '\n';
    }
    std::printf("wrote %zu rows to %s\n", f.size(), path.c_str());
}

// ---------------------------------------------------------------------------
// §4  Strategy: sma200_structure — a line-for-line port of the Rust version.
//
// 200-day SMA + market structure (Trading Momentum, after Weinstein /
// O'Neil / Shannon). Structure is read off confirmed swing pivots (fractal,
// SWING bars each side; a pivot at bar j is only known at bar j + SWING, so
// there is a built-in confirmation lag and no lookahead):
//
//   uptrend   : last pivot high > prior pivot high AND
//               last pivot low  > prior pivot low      (HH + HL)
//   downtrend : mirror                                  (LH + LL)
//
// Signals fire only on the bar structure FLIPS, not while it persists:
//   buy  — flip to uptrend   AND close > SMA(param)
//   sell — flip to downtrend AND close < SMA(param)
// param = SMA length, default 200. Signals are written to bar i + 1.
// ---------------------------------------------------------------------------
BuySell sma200_structure(const Frame& df, double param) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t sma_len = param > 0.0 ? static_cast<std::size_t>(param) : 200;
    const std::size_t SWING = 5;
    const std::size_t warmup = sma_len + SWING + 1;
    if (len <= warmup) return out;

    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;
    auto at = [](const std::vector<double>& v, std::size_t i) {
        return i < v.size() ? v[i] : NAN_D;
    };

    // SMA(sma_len) on close; NaN until a full, clean window exists.
    std::vector<double> sma(len, NAN_D);
    double sum = 0.0;
    std::size_t valid = 0;
    for (std::size_t i = 0; i < len; ++i) {
        const double c = at(close, i);
        if (!std::isnan(c)) { sum += c; ++valid; }
        if (i >= sma_len) {
            const double o = at(close, i - sma_len);
            if (!std::isnan(o)) { sum -= o; --valid; }
        }
        if (i + 1 >= sma_len && valid == sma_len) sma[i] = sum / static_cast<double>(sma_len);
    }

    // Last two confirmed pivot highs / lows; structure: 1 up, -1 down, 0 none.
    double prev_ph = NAN_D, last_ph = NAN_D;
    double prev_pl = NAN_D, last_pl = NAN_D;
    int structure = 0;

    for (std::size_t i = warmup; i + 1 < len; ++i) {
        // Pivot centred at j becomes confirmable at bar i = j + SWING.
        const std::size_t j = i - SWING;
        const double hj = at(high, j);
        const double lj = at(low, j);

        bool is_ph = !std::isnan(hj);
        if (is_ph) {
            for (std::size_t k = j - SWING; k <= j + SWING; ++k) {
                if (k == j) continue;
                const double hk = at(high, k);
                // Ties go to the first occurrence (k < j disqualifies).
                if (std::isnan(hk) || hk > hj || (hk == hj && k < j)) { is_ph = false; break; }
            }
        }
        bool is_pl = !std::isnan(lj);
        if (is_pl) {
            for (std::size_t k = j - SWING; k <= j + SWING; ++k) {
                if (k == j) continue;
                const double lk = at(low, k);
                if (std::isnan(lk) || lk < lj || (lk == lj && k < j)) { is_pl = false; break; }
            }
        }

        bool new_pivot = false;
        if (is_ph) { prev_ph = last_ph; last_ph = hj; new_pivot = true; }
        if (is_pl) { prev_pl = last_pl; last_pl = lj; new_pivot = true; }
        if (!new_pivot || std::isnan(prev_ph) || std::isnan(prev_pl)) continue;

        const bool up = last_ph > prev_ph && last_pl > prev_pl;
        const bool down = last_ph < prev_ph && last_pl < prev_pl;
        const int new_structure = up ? 1 : (down ? -1 : 0);

        const double c_i = at(close, i);
        const double s_i = sma[i];
        if (!std::isnan(c_i) && !std::isnan(s_i)) {
            if (new_structure == 1 && structure != 1 && c_i > s_i && out.buy[i] == 0)
                out.buy[i + 1] = 1;
            if (new_structure == -1 && structure != -1 && c_i < s_i && out.sell[i] == 0)
                out.sell[i + 1] = -1;
        }
        structure = new_structure;
    }
    return out;
}

// The registry — the C++ counterpart of strategy_config.rs. Adding a
// strategy later = write the function, add one line here.
const std::vector<Strategy> STRATEGIES = {
    {"sma200_structure", &sma200_structure, 200.0},
};

// ---------------------------------------------------------------------------
// §5  The engine: backtest_performance + compute_metrics, ported from lib.rs.
//
// Both accounting approaches run over per-bar result arrays. A trade's
// result (in price points) is recorded at its EXIT bar; every other bar
// stays 0.0, and the zeros take part in the metrics — as in the Rust code.
// ---------------------------------------------------------------------------
struct Metrics {
    double expectancy = 0.0, profit_factor = 0.0, hit_ratio = 0.0;
    double realized_risk_reward = 0.0, avg_gain = 0.0, avg_loss = 0.0;
    double max_gain = 0.0, max_loss = 0.0;
    double sharpe_ratio = 0.0, sortino_ratio = 0.0;
    double max_drawdown = 0.0, calmar_ratio = 0.0;
    double win_loss_ratio = 0.0, recovery_factor = 0.0, profit_per_trade = 0.0;
    int buys = 0, sells = 0, trades = 0;
};

Metrics compute_metrics(const std::vector<double>& total_result, int buys, int sells) {
    Metrics m;
    m.buys = buys;
    m.sells = sells;
    if (total_result.empty()) return m;

    std::vector<double> profits, losses;
    for (double x : total_result) {
        if (x > 0.0) profits.push_back(x);
        else if (x < 0.0) losses.push_back(x);
    }
    const double sum_profits = std::accumulate(profits.begin(), profits.end(), 0.0);
    const double sum_losses = std::abs(std::accumulate(losses.begin(), losses.end(), 0.0));

    m.profit_factor = sum_losses > 0.0 ? std::min(999.0, sum_profits / sum_losses) : 0.0;
    const std::size_t closed = profits.size() + losses.size();
    m.hit_ratio = closed > 0 ? 100.0 * static_cast<double>(profits.size()) / static_cast<double>(closed) : 0.0;
    m.avg_gain = !profits.empty() ? sum_profits / static_cast<double>(profits.size()) : 0.0;
    m.avg_loss = !losses.empty() ? sum_losses / static_cast<double>(losses.size()) : 0.0;
    m.realized_risk_reward = m.avg_loss > 0.0 ? m.avg_gain / m.avg_loss : 0.0;
    m.trades = static_cast<int>(std::count_if(total_result.begin(), total_result.end(),
                                              [](double x) { return x != 0.0; }));
    m.expectancy = closed > 0
        ? m.avg_gain * (m.hit_ratio / 100.0) - (1.0 - m.hit_ratio / 100.0) * m.avg_loss
        : 0.0;
    m.max_gain = !profits.empty() ? *std::max_element(profits.begin(), profits.end()) : 0.0;
    m.max_loss = !losses.empty() ? *std::min_element(losses.begin(), losses.end()) : 0.0;

    const double n = static_cast<double>(total_result.size());
    const double mean = std::accumulate(total_result.begin(), total_result.end(), 0.0) / n;
    if (total_result.size() > 1) {
        double sq = 0.0;
        for (double x : total_result) sq += (x - mean) * (x - mean);
        const double std_dev = std::sqrt(sq / (n - 1.0));
        m.sharpe_ratio = std_dev > 0.0 ? (mean / std_dev) * std::sqrt(252.0) : 0.0;

        double down_sq = 0.0;
        for (double x : total_result) if (x < 0.0) down_sq += x * x;
        const double downside = std::sqrt(down_sq / n);
        m.sortino_ratio = downside > 0.0 ? (mean / downside) * std::sqrt(252.0) : 0.0;
    }

    double peak = total_result[0];
    double max_dd = 0.0;
    for (double v : total_result) {
        if (v > peak) peak = v;
        max_dd = std::max(max_dd, peak - v);
    }
    m.max_drawdown = max_dd;
    m.calmar_ratio = max_dd > 0.0 ? mean / max_dd : 0.0;
    m.win_loss_ratio = m.avg_loss > 0.0 ? m.avg_gain / m.avg_loss : 0.0;
    m.recovery_factor = max_dd > 0.0 ? sum_profits / max_dd : 0.0;
    m.profit_per_trade = m.trades > 0 ? sum_profits / m.trades : 0.0;
    return m;
}

struct Decision {
    std::string date;
    const char* action;  // "buy" / "sell"
};

struct Performance {
    Metrics approach1;  // next signal of either kind closes
    Metrics approach2;  // "_se": only the opposing signal closes
    std::vector<Decision> decisions;
};

Performance backtest_performance(const Frame& df, const BuySell& side) {
    const std::size_t len = df.size();
    const auto& open = df.open;
    // The Rust engine reads opens with .unwrap_or(0.0), so a null bar counts
    // as 0.0 in P&L math; our nulls are NaN, so map them the same way here.
    // (Strategies, by contrast, see NaN and skip the bar, as in Rust.)
    auto open_at = [&open](std::size_t i) { return std::isnan(open[i]) ? 0.0 : open[i]; };
    std::vector<double> long_result(len, 0.0), short_result(len, 0.0);
    std::vector<double> long_result_se(len, 0.0), short_result_se(len, 0.0);

    // Approach 1: buy OR sell signal closes the position (variable holding).
    for (std::size_t i = 0; i < len; ++i) {
        if (side.buy[i] == 1) {
            for (std::size_t a = i + 1; a < std::min(i + 1000, len); ++a) {
                if (side.buy[a] == 1 || side.sell[a] == -1) {
                    long_result[a] = open_at(a) - open_at(i);
                    break;
                }
            }
        }
    }
    for (std::size_t i = 0; i < len; ++i) {
        if (side.sell[i] == -1) {
            for (std::size_t a = i + 1; a < std::min(i + 1000, len); ++a) {
                if (side.buy[a] == 1 || side.sell[a] == -1) {
                    short_result[a] = open_at(i) - open_at(a);
                    break;
                }
            }
        }
    }

    // Approach 2 (_se): only an opposing signal closes; a subsequent buy
    // while already long is ignored.
    bool in_long = false;
    double long_entry = 0.0;
    for (std::size_t i = 0; i < len; ++i) {
        if (!in_long && side.buy[i] == 1) {
            in_long = true;
            long_entry = open_at(i);
        } else if (in_long && side.sell[i] == -1) {
            long_result_se[i] = open_at(i) - long_entry;
            in_long = false;
        }
    }
    bool in_short = false;
    double short_entry = 0.0;
    for (std::size_t i = 0; i < len; ++i) {
        if (!in_short && side.sell[i] == -1) {
            in_short = true;
            short_entry = open_at(i);
        } else if (in_short && side.buy[i] == 1) {
            short_result_se[i] = short_entry - open_at(i);
            in_short = false;
        }
    }

    std::vector<double> total(len), total_se(len);
    for (std::size_t i = 0; i < len; ++i) {
        total[i] = long_result[i] + short_result[i];
        total_se[i] = long_result_se[i] + short_result_se[i];
    }

    int buys = 0, sells = 0;
    for (int b : side.buy) buys += b;
    for (int s : side.sell) sells += s;
    sells = std::abs(sells);

    Performance perf;
    perf.approach1 = compute_metrics(total, buys, sells);
    perf.approach2 = compute_metrics(total_se, buys, sells);
    for (std::size_t i = 0; i < len; ++i) {
        if (side.buy[i] == 1) perf.decisions.push_back({df.date[i], "buy"});
        if (side.sell[i] == -1) perf.decisions.push_back({df.date[i], "sell"});
    }
    return perf;
}

// ---------------------------------------------------------------------------
// §6  Reporting.
// ---------------------------------------------------------------------------
void print_metrics(const char* label, const Metrics& m) {
    std::printf("  %s\n", label);
    std::printf("    trades %d (buys %d, sells %d)   expectancy %.4f   profit/trade %.4f\n",
                m.trades, m.buys, m.sells, m.expectancy, m.profit_per_trade);
    std::printf("    profit factor %.2f   hit ratio %.1f%%   avg gain %.4f   avg loss %.4f\n",
                m.profit_factor, m.hit_ratio, m.avg_gain, m.avg_loss);
    std::printf("    max gain %.4f   max loss %.4f   risk/reward %.2f\n",
                m.max_gain, m.max_loss, m.realized_risk_reward);
    std::printf("    sharpe %.2f   sortino %.2f   max drawdown %.4f   calmar %.4f\n",
                m.sharpe_ratio, m.sortino_ratio, m.max_drawdown, m.calmar_ratio);
    std::printf("    recovery factor %.2f   win/loss %.2f\n", m.recovery_factor, m.win_loss_ratio);
}

void run_frame(const Frame& f) {
    std::printf("%s (%s) — %zu bars, %s .. %s\n", f.ticker.c_str(), f.universe.c_str(),
                f.size(), f.date.empty() ? "?" : f.date.front().c_str(),
                f.date.empty() ? "?" : f.date.back().c_str());
    for (const Strategy& s : STRATEGIES) {
        const BuySell side = s.func(f, s.param);
        const Performance perf = backtest_performance(f, side);
        std::printf(" strategy %s (param %.1f): %d buy signals, %d sell signals\n",
                    s.name, s.param, perf.approach1.buys, perf.approach1.sells);
        print_metrics("approach 1 — next signal of either kind closes:", perf.approach1);
        print_metrics("approach 2 — _se, only the opposing signal closes:", perf.approach2);
        if (!perf.decisions.empty()) {
            std::printf("  decisions:");
            for (const Decision& d : perf.decisions)
                std::printf("  %s %s;", d.date.c_str(), d.action);
            std::printf("\n");
        }
    }
    std::printf("\n");
}

// ---------------------------------------------------------------------------
// §8  ClickHouse — compiled only into the backtester_ch binary
//     (-DWITH_CLICKHOUSE, linked against clickhouse-cpp; see CMakeLists.txt).
//
// Mirrors the READ path of the Rust src/clickhouse.rs:
//   get_universe_tickers()  — SELECT DISTINCT Ticker FROM univ WHERE batch=…
//                             (crypto: DISTINCT baseCurrency FROM tiingo.crypto)
//   build_price_query()     — the testing variants (equities: >= 1000 days
//                             from tiingo.usd, adjusted OHLC rounded to 2dp;
//                             crypto: >= 360 days from tiingo.crypto), tickers
//                             processed in chunks of 500, ORDER BY Ticker, date
//   write_price_file()      — except the rows stream into Frames instead of
//                             a CSV file; the backtest then runs in-process.
// Servers, from the Rust ChConnectionType: Ace = 192.168.86.46,
// Mini = 192.168.86.56, user "roger", database "tiingo", password from the
// PG environment variable. String outputs are wrapped in toString(...) and
// the crypto price columns in toFloat64(...); note the server can still
// return a LowCardinality(String) wrapper for a toString() of a
// LowCardinality column, which is why all column reads go through the
// type-checking helpers below instead of raw As<>() calls.
// The score INSERT path (insert_score_dataframe) is not ported yet.
// ---------------------------------------------------------------------------
#ifdef WITH_CLICKHOUSE

// Column access helpers. Column::As<T>() returns nullptr when the column's
// real type is not T — dereferencing that nullptr is a segfault, not an
// exception. That matters here because this schema stores tickers as
// LowCardinality(String) (see the strategy_score DDL in the Rust code), and
// the server can keep the LowCardinality wrapper around a toString() of
// such a column, so As<ColumnString>() fails on it. These helpers accept
// the string flavours the queries can actually return, and turn anything
// else into a readable error naming the real type.
std::string column_string(const clickhouse::ColumnRef& col, std::size_t row, const char* what) {
    if (auto s = col->As<clickhouse::ColumnString>()) return std::string(s->At(row));
    if (auto lc = col->As<clickhouse::ColumnLowCardinality>())
        return std::string(lc->GetItem(row).get<std::string_view>());
    if (auto fs = col->As<clickhouse::ColumnFixedString>()) return std::string(fs->At(row));
    if (auto n = col->As<clickhouse::ColumnNullable>()) {
        if (n->IsNull(row)) return "";
        return column_string(n->Nested(), row, what);
    }
    throw std::runtime_error(std::string("column ") + what + " has unexpected type " +
                             col->GetType().GetName());
}

double column_float(const clickhouse::ColumnRef& col, std::size_t row, const char* what) {
    if (auto f = col->As<clickhouse::ColumnFloat64>()) return f->At(row);
    if (auto f = col->As<clickhouse::ColumnFloat32>()) return f->At(row);
    if (auto n = col->As<clickhouse::ColumnNullable>()) {
        // ClickHouse conversion functions preserve Nullable: the adjusted
        // price columns in tiingo.usd are Nullable, so toFloat64()/round()
        // over them still returns Nullable(Float64). A NULL maps to NaN —
        // the same value the Rust path produced (Option<f64> None -> empty
        // CSV field -> polars null), and the strategies skip NaNs.
        if (n->IsNull(row)) return NAN_D;
        return column_float(n->Nested(), row, what);
    }
    throw std::runtime_error(std::string("column ") + what + " has unexpected type " +
                             col->GetType().GetName());
}

std::string ch_host_for(const std::string& which) {
    if (which == "ace") return "192.168.86.46";
    if (which == "mini") return "192.168.86.56";
    return which;  // anything else is taken as a literal host/IP
}

// The Rust build_price_query(), testing mode (is_production = false).
std::string build_price_query(const std::string& univ, const std::string& ticker_list) {
    if (univ == "Crypto") {
        return "WITH univ AS ("
               " SELECT baseCurrency ticker, toDate(max(date)) maxdate"
               " FROM tiingo.crypto"
               " WHERE baseCurrency IN (" + ticker_list + ")"
               " group by ticker"
               " having count(date) > 360 and COUNT(*) * 2 - COUNT(high) - COUNT(low) = 0"
               " )"
               " SELECT toString(date(formatDateTime(p.date, '%Y-%m-%d %H:%i:%s'))) Date,"
               " toString(u.ticker) Ticker, 'Crypto' as Universe,"
               " toFloat64(open) AS Open, toFloat64(high) AS High, toFloat64(low) AS Low,"
               " toFloat64(close) AS Close, toFloat64(volume) AS Volume"
               " FROM tiingo.crypto p"
               " INNER JOIN univ u ON u.ticker = p.baseCurrency"
               " order by ticker, date";
    }
    return "WITH mdate AS ("
           " SELECT symbol, max(date(formatDateTime(date, '%Y-%m-%d %H:%i:%s'))) AS maxdate"
           " FROM tiingo.usd p"
           " WHERE symbol IN (" + ticker_list + ")"
           " group by symbol"
           " having count(date) >= 1000 and COUNT(*) * 2 - COUNT(adjHigh) - COUNT(adjLow) = 0"
           " )"
           " SELECT toString(date(formatDateTime(p.date, '%Y-%m-%d %H:%i:%s'))) Date"
           " , toString(symbol) AS Ticker"
           " , '" + univ + "' AS Universe"
           " , round(toFloat64(adjOpen), 2) AS Open"
           " , round(toFloat64(adjHigh), 2) AS High"
           " , round(toFloat64(adjLow), 2) AS Low"
           " , round(toFloat64(adjClose), 2) AS Close"
           " , toFloat64(adjVolume) AS Volume"
           " FROM tiingo.usd p"
           " INNER JOIN mdate m ON m.symbol = p.symbol"
           " order by Ticker, date";
}

std::vector<Frame> load_frames_from_clickhouse(const std::string& univ,
                                               const std::string& host_which) {
    const char* password = std::getenv("PG");
    if (!password) {
        std::fprintf(stderr, "PG environment variable is not set (the Rust code requires it too)\n");
        std::exit(1);
    }
    const std::string host = ch_host_for(host_which);

    clickhouse::ClientOptions opts;
    opts.SetHost(host)
        .SetPort(9000)  // native protocol — the Rust client uses HTTP :8123
        .SetUser("roger")
        .SetPassword(password)
        .SetDefaultDatabase("tiingo");
    clickhouse::Client client(opts);

    // Mirror the Rust connect check in get_ch_client().
    client.Select("SELECT version()", [](const clickhouse::Block& block) {
        if (block.GetColumnCount() > 0 && block.GetRowCount() > 0) {
            std::printf("connected to ClickHouse, server version: %s\n",
                        column_string(block[0], 0, "version()").c_str());
        }
    });

    // get_universe_tickers()
    std::vector<std::string> tickers;
    const std::string ticker_query = univ == "Crypto"
        ? "SELECT DISTINCT toString(baseCurrency) AS Ticker FROM tiingo.crypto"
        : "SELECT DISTINCT toString(Ticker) AS Ticker FROM univ WHERE batch = '" + univ + "'";
    client.Select(ticker_query, [&tickers](const clickhouse::Block& block) {
        if (block.GetColumnCount() == 0) return;
        for (std::size_t r = 0; r < block.GetRowCount(); ++r)
            tickers.push_back(column_string(block[0], r, "Ticker"));
    });
    std::printf("universe %s: %zu tickers\n", univ.c_str(), tickers.size());

    // write_price_file()'s chunked query loop, streaming into Frames.
    std::vector<Frame> frames;
    const std::size_t chunk_size = 500;
    for (std::size_t begin = 0; begin < tickers.size(); begin += chunk_size) {
        const std::size_t end = std::min(begin + chunk_size, tickers.size());
        std::string ticker_list;
        for (std::size_t t = begin; t < end; ++t) {
            if (t > begin) ticker_list += ",";
            ticker_list += "'" + tickers[t] + "'";
        }
        std::printf("Executing query for chunk %zu/%zu\n",
                    begin / chunk_size + 1, (tickers.size() + chunk_size - 1) / chunk_size);
        const std::string query = build_price_query(univ, ticker_list);
        client.Select(query, [&frames](const clickhouse::Block& block) {
            if (block.GetColumnCount() == 0 || block.GetRowCount() == 0) return;
            for (std::size_t r = 0; r < block.GetRowCount(); ++r) {
                const std::string ticker = column_string(block[1], r, "Ticker");
                if (frames.empty() || frames.back().ticker != ticker) {
                    Frame f;
                    f.ticker = ticker;
                    f.universe = column_string(block[2], r, "Universe");
                    frames.push_back(std::move(f));
                }
                Frame& f = frames.back();
                f.date.push_back(column_string(block[0], r, "Date"));
                f.open.push_back(column_float(block[3], r, "Open"));
                f.high.push_back(column_float(block[4], r, "High"));
                f.low.push_back(column_float(block[5], r, "Low"));
                f.close.push_back(column_float(block[6], r, "Close"));
                f.volume.push_back(column_float(block[7], r, "Volume"));
            }
        });
    }
    return frames;
}
#endif  // WITH_CLICKHOUSE

}  // namespace

// ---------------------------------------------------------------------------
// §7  main — no arguments runs the synthetic demo.
// ---------------------------------------------------------------------------
int main(int argc, char** argv) {
    std::string csv_path, ch_universe, ch_host = "ace";
    bool write_demo = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--write-demo") write_demo = true;
        else if (arg == "--ch-universe" && i + 1 < argc) ch_universe = argv[++i];
        else if (arg == "--host" && i + 1 < argc) ch_host = argv[++i];
        else if (arg.rfind("--", 0) != 0) csv_path = arg;
        else {
            std::fprintf(stderr, "unknown or incomplete option: %s\n", arg.c_str());
            return 1;
        }
    }

    if (write_demo) {
        write_demo_csv("demo_prices.csv");
        return 0;
    }
    if (!ch_universe.empty()) {
#ifdef WITH_CLICKHOUSE
        try {
            const std::vector<Frame> frames = load_frames_from_clickhouse(ch_universe, ch_host);
            std::printf("loaded %zu ticker frame(s) from ClickHouse\n\n", frames.size());
            for (const Frame& f : frames) run_frame(f);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "ClickHouse error: %s\n", e.what());
            return 1;
        }
        return 0;
#else
        std::fprintf(stderr,
                     "this binary was built without ClickHouse support —\n"
                     "build backtester_ch with CMake (see CMakeLists.txt) and run that instead.\n");
        return 1;
#endif
    }
    if (!csv_path.empty()) {
        const std::vector<Frame> frames = load_price_csv(csv_path);
        std::printf("loaded %zu ticker frame(s) from %s\n\n", frames.size(), csv_path.c_str());
        for (const Frame& f : frames) run_frame(f);
        return 0;
    }
    std::printf("no price file given — running the synthetic demo series\n\n");
    run_frame(make_demo_frame());
    return 0;
}
