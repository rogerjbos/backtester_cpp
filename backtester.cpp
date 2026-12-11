// ============================================================================
//  backtester.cpp — the engine: metrics, both accounting approaches,
//  reporting, and the synthetic demo series. Declarations in backtester.h.
//  (Ported from the Rust lib.rs: compute_metrics / backtest_performance.)
// ============================================================================

#include "backtester.h"

#include "strategies/cross_section.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <numeric>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <tuple>

#include <tabulate/table.hpp>
#include <utility>

const double NAN_D = std::numeric_limits<double>::quiet_NaN();

// Intraday v1 engine settings (see backtester.h). Defaults = daily engine.
EngineConfig ENGINE;

// ---------------------------------------------------------------------------
//  compute_metrics — over a per-bar result array. A trade's result (in
//  price points) sits at its EXIT bar; every other bar is 0.0, and the
//  zeros take part in the Sharpe/Sortino — as in the Rust code.
//
//  Corrections vs the Rust version (Roger opted for correctness over
//  exact comparability, 2026-11-15; see backtester.h):
//    - max_drawdown is measured on the CUMULATIVE P&L curve, not on the
//      raw per-bar result array.
//    - calmar = (mean per-bar P&L x 252) / max_drawdown, and the
//      recovery factor uses NET profit, not gross.
//    - profit_per_trade is NET profit per trade (Rust divided GROSS
//      profit by the trade count — it duplicated a gross figure, not
//      the per-trade expectation).
//    - profit_factor is the 999 cap when there are profits and no
//      losses (Rust reported 0.0, the worst possible value, for an
//      all-winning strategy — which also sorted it last downstream).
//    - win_loss_ratio is winning trades / losing trades BY COUNT,
//      matching its name (Rust computed avg_gain / avg_loss, identical
//      to realized_risk_reward). The no-losses case takes the 999 cap,
//      like profit_factor.
//  Additions with no Rust counterpart (printed output and summary
//  means only — never written to the testing CSV or strategy table):
//  median trade, expectancy t-stat, max consecutive losses.
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
//  drop_isolated_spikes — see backtester.h. Mark-and-sweep against the
//  original neighbours, so a spike cannot shield the point beside it.
// ---------------------------------------------------------------------------
std::size_t drop_isolated_spikes(
    std::vector<std::pair<std::string, double>>& series, double factor) {
    const std::size_t n = series.size();
    if (n < 3 || factor <= 1.0) return 0;
    std::vector<bool> drop(n, false);
    for (std::size_t i = 1; i + 1 < n; ++i) {
        const double p = series[i].second;
        const double prev = series[i - 1].second;
        const double next = series[i + 1].second;
        if (!(p > 0.0) || !(prev > 0.0) || !(next > 0.0)) continue;
        if ((p > factor * prev && p > factor * next) ||
            (factor * p < prev && factor * p < next))
            drop[i] = true;
    }
    std::size_t dropped = 0;
    std::vector<std::pair<std::string, double>> kept;
    kept.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        if (drop[i]) {
            ++dropped;
            continue;
        }
        kept.push_back(series[i]);
    }
    series.swap(kept);
    return dropped;
}

// ---------------------------------------------------------------------------
//  rebase_factor_flips — see backtester.h. `factor` is the cumulative
//  product of the jumps removed so far; dividing by it keeps the
//  whole series on the first vintage's adjustment baseline.
// ---------------------------------------------------------------------------
std::size_t rebase_factor_flips(std::vector<double>& adj,
                                const std::vector<double>& close,
                                const std::vector<double>& split_factor,
                                const std::vector<double>& div_cash,
                                double band) {
    const std::size_t n = adj.size();
    if (n < 2 || band <= 1.0) return 0;
    std::size_t flips = 0;
    double factor = 1.0;
    double prev_ratio = 0.0;
    bool have_prev = false;
    for (std::size_t i = 0; i < n; ++i) {
        if (!(adj[i] > 0.0) || !(close[i] > 0.0)) {
            adj[i] /= factor;
            continue;
        }
        const double ratio = adj[i] / close[i];
        if (have_prev && prev_ratio > 0.0) {
            const double jump = ratio / prev_ratio;
            if ((jump > band || jump < 1.0 / band) &&
                split_factor[i] == 1.0 && div_cash[i] == 0.0) {
                factor *= jump;
                ++flips;
            }
        }
        adj[i] /= factor;
        prev_ratio = ratio;
        have_prev = true;
    }
    return flips;
}

// ---------------------------------------------------------------------------
//  data_quality_reason — see backtester.h for the four checks. The
//  structural pass runs first, so the ratio tests below only ever see
//  positive prices.
// ---------------------------------------------------------------------------
std::string data_quality_reason(const Frame& f, bool apply_scale) {
    const std::size_t n = f.size();

    for (std::size_t i = 0; i < n; ++i) {
        const double o = f.open[i], h = f.high[i], l = f.low[i], c = f.close[i];
        if (std::isnan(o) || std::isnan(h) || std::isnan(l) || std::isnan(c))
            return "structural";
        if (o <= 0.0 || h <= 0.0 || l <= 0.0 || c <= 0.0) return "structural";
        if (h < std::max(o, c) || l > std::min(o, c) || h < l) return "structural";
    }

    const auto spike = [n](const std::vector<double>& s) {
        for (std::size_t i = 1; i + 1 < n; ++i) {
            const double prev = s[i - 1], cur = s[i], next = s[i + 1];
            if ((cur > 5.0 * prev && cur > 5.0 * next) ||
                (cur < 0.2 * prev && cur < 0.2 * next))
                return true;
        }
        return false;
    };
    if (spike(f.close) || spike(f.open)) return "spike";

    if (apply_scale && n > 0) {
        std::vector<double> closes = f.close;
        std::sort(closes.begin(), closes.end());
        const double median = closes[n / 2];
        if (median < 0.10 && closes.back() > 100.0 * median) return "scale";

        // Range: the all-time max close against the current level (the
        // median of the last 252 bars). Split-compounded series pass the
        // checks above — their inflated bars are consistent and persist
        // for years — so they need this level comparison instead.
        const std::size_t tail = std::min<std::size_t>(n, 252);
        std::vector<double> recent(f.close.end() - tail, f.close.end());
        std::sort(recent.begin(), recent.end());
        const double recent_median = recent[recent.size() / 2];
        if (recent_median > 0.0 && closes.back() > 100.0 * recent_median)
            return "range";
    }
    return "";
}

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

    m.profit_factor = sum_losses > 0.0 ? std::min(999.0, sum_profits / sum_losses)
                                       : (sum_profits > 0.0 ? 999.0 : 0.0);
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
        m.sharpe_ratio = std_dev > 0.0 ? (mean / std_dev) * std::sqrt(ENGINE.bars_per_year) : 0.0;

        double down_sq = 0.0;
        for (double x : total_result) if (x < 0.0) down_sq += x * x;
        const double downside = std::sqrt(down_sq / n);
        m.sortino_ratio = downside > 0.0 ? (mean / downside) * std::sqrt(ENGINE.bars_per_year) : 0.0;
    }

    // Drawdown of the cumulative P&L curve: run the results forward as
    // an equity line (starting at 0) and take the worst peak-to-trough.
    double equity = 0.0, peak = 0.0, max_dd = 0.0;
    for (double v : total_result) {
        equity += v;
        if (equity > peak) peak = equity;
        max_dd = std::max(max_dd, peak - equity);
    }
    const double net_profit = sum_profits - sum_losses;
    m.max_drawdown = max_dd;
    m.calmar_ratio = max_dd > 0.0 ? (mean * ENGINE.bars_per_year) / max_dd : 0.0;
    // Win/loss by COUNT, as the name says: winning trades / losing
    // trades. (Rust computed avg_gain / avg_loss here — a second copy
    // of realized_risk_reward above.) No losing trades takes the same
    // 999 cap as profit_factor; no winning trades is 0.
    m.win_loss_ratio = !losses.empty()
                           ? static_cast<double>(profits.size()) /
                                 static_cast<double>(losses.size())
                           : (profits.empty() ? 0.0 : 999.0);
    m.recovery_factor = max_dd > 0.0 ? net_profit / max_dd : 0.0;
    m.profit_per_trade = m.trades > 0 ? net_profit / m.trades : 0.0;

    // Trade-level additions, over the closed trades (the nonzero
    // entries) in exit order: the median result; the expectancy t-stat,
    // expectancy / (sample std-dev of the trade results / sqrt(trades))
    // — the mean of the trade results IS expectancy, net / trades; and
    // the longest run of consecutive losing trades (zero bars are not
    // trades and neither extend nor break a streak).
    if (m.trades > 0) {
        std::vector<double> trade_results;
        trade_results.reserve(static_cast<std::size_t>(m.trades));
        int streak = 0;
        for (double x : total_result) {
            if (x == 0.0) continue;
            trade_results.push_back(x);
            streak = x < 0.0 ? streak + 1 : 0;
            m.max_consecutive_losses = std::max(m.max_consecutive_losses, streak);
        }
        std::vector<double> sorted = trade_results;
        std::sort(sorted.begin(), sorted.end());
        const std::size_t mid = sorted.size() / 2;
        m.median_trade = sorted.size() % 2 == 1
                             ? sorted[mid]
                             : 0.5 * (sorted[mid - 1] + sorted[mid]);
        if (trade_results.size() > 1) {
            double sq = 0.0;
            for (double x : trade_results) sq += (x - m.expectancy) * (x - m.expectancy);
            const double sd =
                std::sqrt(sq / (static_cast<double>(trade_results.size()) - 1.0));
            m.expectancy_tstat =
                sd > 0.0 ? m.expectancy /
                               (sd / std::sqrt(static_cast<double>(trade_results.size())))
                         : 0.0;
        }
    }
    return m;
}

// ---------------------------------------------------------------------------
//  backtest_performance — approach 2 accounting ("_se"), as in lib.rs:
//  only the opposing signal closes a position; repeat signals while
//  in a position are ignored. (The Rust approach 1 — the next signal
//  of either kind closes — was carried as a diagnostic until
//  2026-11-18; nothing used it, so it is no longer computed.)
//  approach2_lo is approach 2 over the long trades only: the pass
//  tracks longs and shorts in separate arrays, so the long-only
//  metrics are exact, not a filter applied afterwards.
//  Entries/exits are priced at the OPEN of the signal bar, which is why
//  strategies write their signals to bar i + 1.
// ---------------------------------------------------------------------------
Performance backtest_performance(const Frame& df, const BuySell& side) {
    const std::size_t len = df.size();
    const auto& open = df.open;
    // The Rust engine reads opens with .unwrap_or(0.0), so a null bar counts
    // as 0.0 in P&L math; our nulls are NaN, so map them the same way here.
    // (Strategies, by contrast, see NaN and skip the bar, as in Rust.)
    auto open_at = [&open](std::size_t i) { return std::isnan(open[i]) ? 0.0 : open[i]; };
    std::vector<double> long_result_se(len, 0.0), short_result_se(len, 0.0);

    // Intraday v1 helpers (both inert unless the flags are passed):
    //  - day_key(i): the calendar-day part of the bar's timestamp, so
    //    "YYYY-MM-DD HH:MM:SS" (5min frames) and "YYYY-MM-DD" (daily
    //    frames) both group by day.
    //  - slip(entry, exit): per-side slippage in price points.
    auto day_key = [&df](std::size_t i) { return df.date[i].substr(0, 10); };
    auto is_last_bar_of_day = [&](std::size_t i) {
        return i + 1 >= len || day_key(i + 1) != day_key(i);
    };
    auto close_at = [&df, &open_at](std::size_t i) {
        return std::isnan(df.close[i]) ? open_at(i) : df.close[i];
    };
    const double slip_rate = ENGINE.slippage_bp / 10000.0;
    auto slip = [&](double entry, double exit_px) {
        return slip_rate * (entry + exit_px);
    };

    // Approach 2 (_se): only an opposing signal closes; a subsequent buy
    // while already long is ignored.
    bool in_long = false;
    double long_entry = 0.0;
    for (std::size_t i = 0; i < len; ++i) {
        if (!in_long && side.buy[i] == 1) {
            in_long = true;
            long_entry = open_at(i);
        } else if (in_long && side.sell[i] == -1) {
            long_result_se[i] = open_at(i) - long_entry - slip(long_entry, open_at(i));
            in_long = false;
        }
        // --eod-flat: force-close at the last bar's close (see header).
        if (ENGINE.eod_flat && in_long && is_last_bar_of_day(i)) {
            long_result_se[i] += close_at(i) - long_entry - slip(long_entry, close_at(i));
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
            short_result_se[i] = short_entry - open_at(i) - slip(short_entry, open_at(i));
            in_short = false;
        }
        if (ENGINE.eod_flat && in_short && is_last_bar_of_day(i)) {
            short_result_se[i] += short_entry - close_at(i) - slip(short_entry, close_at(i));
            in_short = false;
        }
    }

    std::vector<double> total_se(len);
    for (std::size_t i = 0; i < len; ++i)
        total_se[i] = long_result_se[i] + short_result_se[i];

    int buys = 0, sells = 0;
    for (int b : side.buy) buys += b;
    for (int s : side.sell) sells += s;
    sells = std::abs(sells);

    Performance perf;
    perf.approach2 = compute_metrics(total_se, buys, sells);
    perf.approach2_lo = compute_metrics(long_result_se, buys, sells);
    for (std::size_t i = 0; i < len; ++i) {
        if (side.buy[i] == 1) perf.decisions.push_back({df.date[i], "buy"});
        if (side.sell[i] == -1) perf.decisions.push_back({df.date[i], "sell"});
    }
    return perf;
}

// ---------------------------------------------------------------------------
//  Reporting.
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

// Runs every strategy over one frame. (static = file-local, like the old
// anonymous-namespace helpers in the single-file version.)
// With a gate (--gate in main.cpp), the gate strategy's BuySell is
// computed once per frame and every strategy's buys are ANDed against
// it: a buy survives only on a bar where the gate also buys. Sells are
// never gated. The gate's signals are the finished, already-shifted
// vectors, so the AND preserves the gate's timing exactly.
static FrameResults run_strategies(const Frame& f, const std::vector<Strategy>& strategies,
                                   const Strategy* gate) {
    BuySell gate_side;
    if (gate) gate_side = gate->func(f, gate->param);
    FrameResults out;
    for (const Strategy& s : strategies) {
        BuySell side = s.func(f, s.param);
        if (gate) {
            const std::size_t n = std::min(side.buy.size(), gate_side.buy.size());
            for (std::size_t i = 0; i < n; ++i)
                if (side.buy[i] != 0 && gate_side.buy[i] == 0) side.buy[i] = 0;
        }
        out.emplace_back(&s, backtest_performance(f, side));
    }
    return out;
}

// ---------------------------------------------------------------------------
//  run_all_frames — a small thread pool over frames. Workers pull the
//  next frame index from an atomic counter until none remain; each writes
//  only its own slot of the results vector, so no locks are needed and
//  the output order matches the input order exactly.
// ---------------------------------------------------------------------------
std::vector<FrameResults> run_all_frames(const std::vector<Frame>& frames,
                                         const std::vector<Strategy>& strategies,
                                         unsigned threads, const Strategy* gate) {
    std::vector<FrameResults> results(frames.size());
    if (frames.empty()) return results;

    // Cross-sectional pre-pass: when liq_mom is among the selected
    // strategies or is the gate, build its ADV60 percentile cutoffs
    // from the loaded frames before the pool starts (see
    // strategies/cross_section.h). The quantiles in play are the
    // liq_mom registry params actually selected.
    {
        std::vector<double> quantiles;
        auto want = [&quantiles](const Strategy& s) {
            if (std::string(s.name) == "liq_mom" &&
                std::find(quantiles.begin(), quantiles.end(), s.param) ==
                    quantiles.end())
                quantiles.push_back(s.param);
        };
        for (const Strategy& s : strategies) want(s);
        if (gate) want(*gate);
        if (!quantiles.empty()) {
            // date -> every loaded ticker's ADV60 that day
            std::map<std::string, std::vector<double>> by_date;
            for (const Frame& f : frames) {
                double sum = 0.0;
                std::size_t bad = 0;
                for (std::size_t i = 0; i < f.size(); ++i) {
                    const double dv = f.close[i] * f.volume[i];
                    if (std::isfinite(dv)) sum += dv; else ++bad;
                    if (i >= 60) {
                        const double old = f.close[i - 60] * f.volume[i - 60];
                        if (std::isfinite(old)) sum -= old; else --bad;
                    }
                    if (i >= 59 && bad == 0)
                        by_date[f.date[i]].push_back(sum / 60.0);
                }
            }
            auto& table = xsec::adv_cutoff_table();
            table.clear();
            for (const double q : quantiles) {
                auto& cutoffs = table[q];
                for (auto& entry : by_date) {
                    std::vector<double>& values = entry.second;
                    std::sort(values.begin(), values.end());
                    std::size_t k =
                        static_cast<std::size_t>(q * values.size());
                    if (k >= values.size()) k = values.size() - 1;
                    cutoffs[entry.first] = values[k];
                }
            }
        }
    }

    // Cross-sectional pre-pass for the VCP strategies: when any
    // vcp_* strategy is among the selected strategies or is the
    // gate, build the per-date 70th-percentile cutoff of the
    // IBD-style RS score from the loaded frames (see
    // strategies/cross_section.h). The percentile is fixed at
    // 0.70 — Minervini's Trend Template bar is RS >= 70. Inert
    // (and the table stays empty) when no vcp_* strategy runs.
    {
        bool want_rs = false;
        auto want = [&want_rs](const Strategy& s) {
            if (std::string(s.name).rfind("vcp_", 0) == 0) want_rs = true;
        };
        for (const Strategy& s : strategies) want(s);
        if (gate) want(*gate);
        if (want_rs) {
            // date -> every loaded ticker's RS score that day
            std::map<std::string, std::vector<double>> by_date;
            for (const Frame& f : frames) {
                for (std::size_t i = 252; i < f.size(); ++i) {
                    const double c = f.close[i];
                    const double c63 = f.close[i - 63];
                    const double c126 = f.close[i - 126];
                    const double c189 = f.close[i - 189];
                    const double c252 = f.close[i - 252];
                    if (!std::isfinite(c) || !std::isfinite(c63) ||
                        !std::isfinite(c126) || !std::isfinite(c189) ||
                        !std::isfinite(c252))
                        continue;
                    if (c63 <= 0.0 || c126 <= 0.0 || c189 <= 0.0 ||
                        c252 <= 0.0)
                        continue;
                    by_date[f.date[i]].push_back(
                        xsec::rs_score(c, c63, c126, c189, c252));
                }
            }
            auto& table = xsec::rs_cutoff_table();
            table.clear();
            for (auto& entry : by_date) {
                std::vector<double>& values = entry.second;
                std::sort(values.begin(), values.end());
                std::size_t k =
                    static_cast<std::size_t>(0.70 * values.size());
                if (k >= values.size()) k = values.size() - 1;
                table[entry.first] = values[k];
            }
        }
    }
    if (threads == 0) threads = std::thread::hardware_concurrency();
    if (threads == 0) threads = 1;
    threads = std::min<unsigned>(threads, static_cast<unsigned>(frames.size()));

    std::atomic<std::size_t> next{0};
    auto worker = [&] {
        for (;;) {
            const std::size_t i = next.fetch_add(1);
            if (i >= frames.size()) break;
            results[i] = run_strategies(frames[i], strategies, gate);
        }
    };
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; ++t) pool.emplace_back(worker);
    for (std::thread& th : pool) th.join();
    return results;
}

// Formats a number the way the old printf blocks did.
static std::string num(double v, const char* spec = "%.4f") {
    char buf[64];
    std::snprintf(buf, sizeof buf, spec, v);
    return buf;
}

// Renders one strategy's metrics as a tabulate table: metrics down
// the side, approach 2 (_se) and its long-only variant as columns.
// Same numbers as the old printf blocks, in a grid instead of a wall.
static void print_metrics_table(const Metrics& a2, const Metrics& alo) {
    tabulate::Table t;
    t.add_row({"metric", "approach 2 (_se)", "approach 2 (_lo)"});
    t.add_row({"trades", std::to_string(a2.trades), std::to_string(alo.trades)});
    t.add_row({"buys", std::to_string(a2.buys), std::to_string(alo.buys)});
    t.add_row({"sells", std::to_string(a2.sells), std::to_string(alo.sells)});
    t.add_row({"expectancy", num(a2.expectancy), num(alo.expectancy)});
    t.add_row({"profit/trade", num(a2.profit_per_trade), num(alo.profit_per_trade)});
    t.add_row({"median trade", num(a2.median_trade), num(alo.median_trade)});
    t.add_row({"expectancy t-stat", num(a2.expectancy_tstat, "%.2f"),
               num(alo.expectancy_tstat, "%.2f")});
    t.add_row({"profit factor", num(a2.profit_factor, "%.2f"), num(alo.profit_factor, "%.2f")});
    t.add_row({"hit ratio", num(a2.hit_ratio, "%.1f%%"), num(alo.hit_ratio, "%.1f%%")});
    t.add_row({"avg gain", num(a2.avg_gain), num(alo.avg_gain)});
    t.add_row({"avg loss", num(a2.avg_loss), num(alo.avg_loss)});
    t.add_row({"max gain", num(a2.max_gain), num(alo.max_gain)});
    t.add_row({"max loss", num(a2.max_loss), num(alo.max_loss)});
    t.add_row({"max consec. losses", std::to_string(a2.max_consecutive_losses),
               std::to_string(alo.max_consecutive_losses)});
    t.add_row({"risk/reward", num(a2.realized_risk_reward, "%.2f"),
               num(alo.realized_risk_reward, "%.2f")});
    t.add_row({"sharpe", num(a2.sharpe_ratio, "%.2f"), num(alo.sharpe_ratio, "%.2f")});
    t.add_row({"sortino", num(a2.sortino_ratio, "%.2f"), num(alo.sortino_ratio, "%.2f")});
    t.add_row({"max drawdown", num(a2.max_drawdown), num(alo.max_drawdown)});
    t.add_row({"calmar", num(a2.calmar_ratio), num(alo.calmar_ratio)});
    t.add_row({"recovery factor", num(a2.recovery_factor, "%.2f"),
               num(alo.recovery_factor, "%.2f")});
    t.add_row({"win/loss", num(a2.win_loss_ratio, "%.2f"), num(alo.win_loss_ratio, "%.2f")});
    // Minimal style: no outer frame and no lines between data rows —
    // the only separator left is the one under the header. A separator
    // between two rows is drawn only when BOTH adjoining borders are
    // visible, so the header keeps its bottom border and the first data
    // row keeps its top border; every other border is hidden.
    for (std::size_t i = 0; i < t.size(); ++i) {
        t[i].format().hide_border_left().hide_border_right();
        if (i > 0) t[i].format().hide_border_bottom();
        if (i != 1) t[i].format().hide_border_top();
    }
    t[0].format().font_style({tabulate::FontStyle::bold});
    t.column(1).format().font_align(tabulate::FontAlign::right);
    t.column(2).format().font_align(tabulate::FontAlign::right);
    std::cout << t << "\n";
}

void print_results(const Frame& f, const FrameResults& results, bool verbose) {
    std::printf("%s (%s) — %zu bars, %s .. %s\n", f.ticker.c_str(), f.universe.c_str(),
                f.size(), f.date.empty() ? "?" : f.date.front().c_str(),
                f.date.empty() ? "?" : f.date.back().c_str());
    for (const auto& [strat, perf] : results) {
        const Strategy& s = *strat;
        std::printf(" strategy %s (param %g): %d buy signals, %d sell signals\n",
                    s.name, s.param, perf.approach2.buys, perf.approach2.sells);
        print_metrics_table(perf.approach2, perf.approach2_lo);
        if (verbose && !perf.decisions.empty()) {
            std::printf("  decisions:");
            for (const Decision& d : perf.decisions)
                std::printf("  %s %s;", d.date.c_str(), d.action);
            std::printf("\n");
        }
    }
    std::printf("\n");
}

// Convenience wrapper for the single-frame case (the demo): compute, then print.
void run_frame(const Frame& f, const std::vector<Strategy>& strategies) {
    // The demo is a single frame, where the decisions are the point —
    // always verbose here. Universe runs go through main, which passes
    // its --verbose flag (default off).
    print_results(f, run_strategies(f, strategies, nullptr), true);
}

// ---------------------------------------------------------------------------
//  Synthetic demo data. A deterministic three-regime series built from
//  turning points: an uptrend staircase (each swing high and low 8 points
//  above the last), then a downtrend staircase (each 8 below), then up
//  again — exactly the HH+HL / LH+LL patterns the structure logic reads.
//  Legs are 35 bars, linearly interpolated. Dates are consecutive calendar
//  days from 2023-01-02.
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
//  Scoring — load_testing_metrics + build_score_rows (see backtester.h).
//  The aggregation mirrors the Rust score(): group signals by
//  (date, universe, ticker); side nets buys against sells; each metric is
//  the sum of the firing strategies' testing metrics, negated for sells
//  except profit_factor; everything rounded to 2 decimals at the end.
// ---------------------------------------------------------------------------
static std::string trim_field(const std::string& s) {
    const auto b = s.find_first_not_of(" \t\r\n\"");
    if (b == std::string::npos) return "";
    const auto e = s.find_last_not_of(" \t\r\n\"");
    return s.substr(b, e - b + 1);
}

static std::vector<std::string> split_fields(const std::string& line) {
    std::vector<std::string> out;
    std::stringstream ss(line);
    std::string cell;
    while (std::getline(ss, cell, ',')) out.push_back(cell);
    return out;
}

static double parse_field(const std::string& s) {
    const std::string t = trim_field(s);
    if (t.empty()) return 0.0;
    try {
        return std::stod(t);
    } catch (...) {
        return 0.0;
    }
}

TestingMetrics load_testing_metrics(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot open testing file " + path);
    std::string line;
    if (!std::getline(in, line)) throw std::runtime_error(path + " is empty");
    const auto header = split_fields(line);
    std::map<std::string, std::size_t> col;
    for (std::size_t i = 0; i < header.size(); ++i) col[trim_field(header[i])] = i;
    auto cell = [&](const std::vector<std::string>& cells, const char* name) -> std::string {
        const auto it = col.find(name);
        if (it == col.end() || it->second >= cells.size()) return "";
        return cells[it->second];
    };

    TestingMetrics out;
    while (std::getline(in, line)) {
        if (trim_field(line).empty()) continue;
        const auto cells = split_fields(line);
        StrategyMetrics m;
        m.risk_reward = parse_field(cell(cells, "risk_reward"));
        m.sharpe_ratio = parse_field(cell(cells, "sharpe_ratio"));
        m.sortino_ratio = parse_field(cell(cells, "sortino_ratio"));
        m.max_drawdown = parse_field(cell(cells, "max_drawdown"));
        m.calmar_ratio = parse_field(cell(cells, "calmar_ratio"));
        m.win_loss_ratio = parse_field(cell(cells, "win_loss_ratio"));
        m.recovery_factor = parse_field(cell(cells, "recovery_factor"));
        m.profit_per_trade = parse_field(cell(cells, "profit_per_trade"));
        m.expectancy = parse_field(cell(cells, "expectancy"));
        m.profit_factor = parse_field(cell(cells, "profit_factor"));
        out[{trim_field(cell(cells, "strategy")), trim_field(cell(cells, "universe"))}] = m;
    }
    return out;
}

static double round2(double x) { return std::round(x * 100.0) / 100.0; }

std::vector<ScoreRow> build_score_rows(const std::vector<Frame>& frames,
                                       const std::vector<FrameResults>& all_results,
                                       const TestingMetrics& testing) {
    // (date, universe, ticker) -> separate buy/sell accumulators, because
    // the Rust score() rounds after EACH group_by stage: buys are summed
    // and rounded, sells are summed (negated) and rounded, then the two
    // are summed and rounded again. Mirroring the stages keeps the cents
    // identical. std::map keeps the output sorted by key.
    struct Acc {
        long long side = 0;
        long long buys = 0, sells = 0;
        StrategyMetrics buy, sell;  // sell metrics stored already negated
    };
    std::map<std::tuple<std::string, std::string, std::string>, Acc> acc;
    for (std::size_t fi = 0; fi < frames.size(); ++fi) {
        const Frame& f = frames[fi];
        for (const auto& [strat, perf] : all_results[fi]) {
            const auto tit = testing.find({strat->name, f.universe});
            for (const Decision& d : perf.decisions) {
                const bool is_buy = std::string(d.action) == "buy";
                Acc& a = acc[{d.date, f.universe, f.ticker}];
                a.side += is_buy ? 1 : -1;
                if (is_buy) ++a.buys; else ++a.sells;
                if (tit != testing.end()) {
                    const StrategyMetrics& t = tit->second;
                    StrategyMetrics& m = is_buy ? a.buy : a.sell;
                    const double sign = is_buy ? 1.0 : -1.0;
                    m.risk_reward += sign * t.risk_reward;
                    m.sharpe_ratio += sign * t.sharpe_ratio;
                    m.sortino_ratio += sign * t.sortino_ratio;
                    m.max_drawdown += sign * t.max_drawdown;
                    m.calmar_ratio += sign * t.calmar_ratio;
                    m.win_loss_ratio += sign * t.win_loss_ratio;
                    m.recovery_factor += sign * t.recovery_factor;
                    m.profit_per_trade += sign * t.profit_per_trade;
                    m.expectancy += sign * t.expectancy;
                    m.profit_factor += t.profit_factor;  // unsigned, as in Rust
                }
            }
        }
    }
    auto rounded = [](StrategyMetrics m) {
        m.risk_reward = round2(m.risk_reward);
        m.sharpe_ratio = round2(m.sharpe_ratio);
        m.sortino_ratio = round2(m.sortino_ratio);
        m.max_drawdown = round2(m.max_drawdown);
        m.calmar_ratio = round2(m.calmar_ratio);
        m.win_loss_ratio = round2(m.win_loss_ratio);
        m.recovery_factor = round2(m.recovery_factor);
        m.profit_per_trade = round2(m.profit_per_trade);
        m.expectancy = round2(m.expectancy);
        m.profit_factor = round2(m.profit_factor);
        return m;
    };
    std::vector<ScoreRow> rows;
    for (auto& [key, a] : acc) {
        const StrategyMetrics b = rounded(a.buy), s = rounded(a.sell);
        ScoreRow row;
        row.date = std::get<0>(key);
        row.universe = std::get<1>(key);
        row.ticker = std::get<2>(key);
        row.side = a.side;
        row.buys = a.buys;
        row.sells = a.sells;
        StrategyMetrics& m = row.metrics;
        m.risk_reward = round2(b.risk_reward + s.risk_reward);
        m.sharpe_ratio = round2(b.sharpe_ratio + s.sharpe_ratio);
        m.sortino_ratio = round2(b.sortino_ratio + s.sortino_ratio);
        m.max_drawdown = round2(b.max_drawdown + s.max_drawdown);
        m.calmar_ratio = round2(b.calmar_ratio + s.calmar_ratio);
        m.win_loss_ratio = round2(b.win_loss_ratio + s.win_loss_ratio);
        m.recovery_factor = round2(b.recovery_factor + s.recovery_factor);
        m.profit_per_trade = round2(b.profit_per_trade + s.profit_per_trade);
        m.expectancy = round2(b.expectancy + s.expectancy);
        m.profit_factor = round2(b.profit_factor + s.profit_factor);
        rows.push_back(std::move(row));
    }
    return rows;
}

// ---------------------------------------------------------------------------
//  Summary stage — summarize_performance + write_testing_csv (see
//  backtester.h). The canonical summary uses approach 2 only: one
//  sample per ticker. This deliberately departs from the Rust
//  save_backtest() -> summary_performance() path, which pooled both
//  accounting approaches as samples. Since 2026-11-18 each strategy
//  produces TWO rows: the plain name (approach 2, long/short) and
//  "<name>_lo" (approach 2 over the long trades only).
// ---------------------------------------------------------------------------
// The summary verdict, shared by the sort below and the printed column
// in print_testing_summary so the two can never disagree: a strategy is
// good when its mean expectancy is positive AND its mean expectancy
// t-stat clears the bar.
bool summary_good(const TestingRow& r, double min_tstat) {
    return r.expectancy > 0.0 && r.expectancy_tstat >= min_tstat;
}

std::vector<TestingRow> summarize_performance(const std::vector<Frame>& frames,
                                              const std::vector<FrameResults>& all_results,
                                              double min_tstat, bool keep_all) {
    struct Sums {
        double hit_ratio = 0.0, risk_reward = 0.0, avg_gain = 0.0, avg_loss = 0.0;
        double max_gain = 0.0, max_loss = 0.0, buys = 0.0, sells = 0.0, trades = 0.0;
        double sharpe = 0.0, sortino = 0.0, max_dd = 0.0, calmar = 0.0;
        double win_loss = 0.0, recovery = 0.0, ppt = 0.0, expectancy = 0.0, pf = 0.0;
        double median = 0.0, tstat = 0.0, streak = 0.0, pos_exp = 0.0;
        long long n = 0;
        void add(const Metrics& m) {
            hit_ratio += m.hit_ratio;
            risk_reward += m.realized_risk_reward;
            avg_gain += m.avg_gain;
            avg_loss += m.avg_loss;
            max_gain += m.max_gain;
            max_loss += m.max_loss;
            buys += m.buys;
            sells += m.sells;
            trades += m.trades;
            sharpe += m.sharpe_ratio;
            sortino += m.sortino_ratio;
            max_dd += m.max_drawdown;
            calmar += m.calmar_ratio;
            win_loss += m.win_loss_ratio;
            recovery += m.recovery_factor;
            ppt += m.profit_per_trade;
            expectancy += m.expectancy;
            pf += m.profit_factor;
            median += m.median_trade;
            tstat += m.expectancy_tstat;
            streak += m.max_consecutive_losses;
            if (m.expectancy > 0.0) pos_exp += 1.0;
            ++n;
        }
    };
    std::map<std::pair<std::string, std::string>, Sums> groups;
    for (std::size_t fi = 0; fi < frames.size(); ++fi) {
        for (const auto& [strat, perf] : all_results[fi]) {
            Sums& s = groups[{strat->name, frames[fi].universe}];
            s.add(perf.approach2);
            Sums& lo =
                groups[{std::string(strat->name) + "_lo", frames[fi].universe}];
            lo.add(perf.approach2_lo);
        }
    }

    std::vector<TestingRow> rows;
    for (const auto& [key, s] : groups) {
        const double n = static_cast<double>(s.n);
        TestingRow r;
        r.strategy = key.first;
        r.universe = key.second;
        r.hit_ratio = s.hit_ratio / n;
        r.risk_reward = s.risk_reward / n;
        r.avg_gain = s.avg_gain / n;
        r.avg_loss = s.avg_loss / n;
        r.max_gain = s.max_gain / n;
        r.max_loss = s.max_loss / n;
        r.buys = s.buys / n;
        r.sells = s.sells / n;
        r.trades = s.trades / n;
        r.n = s.n;
        r.sharpe_ratio = s.sharpe / n;
        r.sortino_ratio = s.sortino / n;
        r.max_drawdown = s.max_dd / n;
        r.calmar_ratio = s.calmar / n;
        r.win_loss_ratio = s.win_loss / n;
        r.recovery_factor = s.recovery / n;
        r.profit_per_trade = s.ppt / n;
        r.expectancy = s.expectancy / n;
        r.profit_factor = s.pf / n;
        r.median_trade = s.median / n;
        r.expectancy_tstat = s.tstat / n;
        r.max_consecutive_losses = s.streak / n;
        r.breadth = 100.0 * s.pos_exp / n;
        // Rust: filter trades > 3 — skipped when keep_all (--only runs),
        // where a named strategy is reported however little it traded.
        if (keep_all || r.trades > 3.0) rows.push_back(std::move(r));
    }
    // Verdict tiers: "good" clears the summary_good bar; "best" is the
    // top BEST_TIER_N good BASE strategies by mean expectancy t-stat
    // (ties by expectancy, then name, so the cut is deterministic).
    // _lo rows can be good but never best: they are views, not
    // strategies, and their mean t-stats degenerate (near-zero
    // dispersion across a handful of trades reads as t in the billions).
    {
        std::vector<TestingRow*> good_base;
        for (auto& r : rows) {
            const bool is_lo = r.strategy.size() >= 3 &&
                               r.strategy.compare(r.strategy.size() - 3, 3, "_lo") == 0;
            r.tier = summary_good(r, min_tstat) ? "good" : "bad";
            if (r.tier == "good" && !is_lo) good_base.push_back(&r);
        }
        std::stable_sort(good_base.begin(), good_base.end(),
                         [](const TestingRow* a, const TestingRow* b) {
                             if (a->expectancy_tstat != b->expectancy_tstat)
                                 return a->expectancy_tstat > b->expectancy_tstat;
                             if (a->expectancy != b->expectancy)
                                 return a->expectancy > b->expectancy;
                             return a->strategy < b->strategy;
                         });
        for (std::size_t i = 0; i < good_base.size() && i < BEST_TIER_N; ++i)
            good_base[i]->tier = "best";
    }
    // Sort: best tier first, then good, then bad — profit factor
    // descending within each tier — so the strategies that clear the
    // bar sit at the top of the table and the file, instead of being
    // buried under inflated profit factors.
    const auto tier_rank = [](const TestingRow& r) {
        return r.tier == "best" ? 0 : r.tier == "good" ? 1 : 2;
    };
    std::stable_sort(rows.begin(), rows.end(),
                     [&tier_rank](const TestingRow& a, const TestingRow& b) {
                         const int ra = tier_rank(a), rb = tier_rank(b);
                         if (ra != rb) return ra < rb;
                         return a.profit_factor > b.profit_factor;
                     });
    return rows;
}

void write_testing_csv(const std::string& path, const std::vector<TestingRow>& rows) {
    const std::filesystem::path p(path);
    if (p.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
        if (ec) throw std::runtime_error("cannot create directory for " + path);
    }
    std::ofstream out(path);
    if (!out) throw std::runtime_error("cannot open " + path + " for writing");
    // Shortest round-trip formatting, like the Rust CsvWriter's float output.
    auto num = [](double v) {
        char buf[40];
        const auto res = std::to_chars(buf, buf + sizeof buf, v);
        return std::string(buf, res.ptr);
    };
    out << "strategy,universe,hit_ratio,risk_reward,avg_gain,avg_loss,max_gain,max_loss,"
           "buys,sells,trades,N,sharpe_ratio,sortino_ratio,max_drawdown,calmar_ratio,"
           "win_loss_ratio,recovery_factor,profit_per_trade,expectancy,profit_factor\n";
    for (const TestingRow& r : rows) {
        out << r.strategy << ',' << r.universe << ',' << num(r.hit_ratio) << ','
            << num(r.risk_reward) << ',' << num(r.avg_gain) << ',' << num(r.avg_loss) << ','
            << num(r.max_gain) << ',' << num(r.max_loss) << ',' << num(r.buys) << ','
            << num(r.sells) << ',' << num(r.trades) << ',' << r.n << ','
            << num(r.sharpe_ratio) << ',' << num(r.sortino_ratio) << ','
            << num(r.max_drawdown) << ',' << num(r.calmar_ratio) << ','
            << num(r.win_loss_ratio) << ',' << num(r.recovery_factor) << ','
            << num(r.profit_per_trade) << ',' << num(r.expectancy) << ','
            << num(r.profit_factor) << '\n';
    }
    std::printf("wrote %zu testing row(s) to %s\n", rows.size(), path.c_str());
}

// Prints the summary rows (already filtered to mean trades > 3 —
// unless an --only run kept them all — and sorted by profit factor)
// as a compact table. This is where the
// addition metrics and breadth are visible: the testing CSV keeps the
// exact Rust format and has no columns for them. Same minimal style
// as print_metrics_table — separator under the header only.
void print_testing_summary(const std::vector<TestingRow>& rows, double min_tstat,
                           std::size_t max_rows) {
    if (rows.empty()) return;
    // The verdict column (summary_good, shared with the sort in
    // summarize_performance): both conditions, so a large but
    // insignificant expectancy (few trades, one big winner) does not
    // pass, and neither does a significant loser. Derived from the
    // row's existing fields; nothing is stored.
    const auto verdict = [min_tstat](const TestingRow& r) {
        if (!r.tier.empty()) return r.tier;
        return std::string(summary_good(r, min_tstat) ? "good" : "bad");
    };
    // Count verdicts over every row first: the print cap below must
    // never hide a best/good row, and the footer counts stay exact.
    std::size_t best = 0, good = 0, good_lo = 0, total_lo = 0, good_rows = 0;
    for (const TestingRow& r : rows) {
        const bool is_lo = r.strategy.size() >= 3 &&
                           r.strategy.compare(r.strategy.size() - 3, 3, "_lo") == 0;
        if (is_lo) ++total_lo;
        const std::string v = verdict(r);
        if (v == "best") {
            ++best;
            ++good;
            ++good_rows;
        } else if (v == "good") {
            ++good_rows;
            if (is_lo)
                ++good_lo;
            else
                ++good;
        }
    }
    // Rows arrive sorted best -> good -> bad, so a prefix cut only
    // ever omits bad rows. max_rows == 0 prints everything.
    const std::size_t limit =
        max_rows == 0 ? rows.size() : std::max(max_rows, good_rows);
    const std::size_t shown = std::min(limit, rows.size());
    tabulate::Table t;
    t.add_row({"strategy", "universe", "N", "trades", "expectancy", "median",
               "t-stat", "streak", "breadth", "PF", "verdict"});
    for (std::size_t i = 0; i < shown; ++i) {
        const TestingRow& r = rows[i];
        t.add_row({r.strategy, r.universe, std::to_string(r.n), num(r.trades, "%.1f"),
                   num(r.expectancy), num(r.median_trade),
                   num(r.expectancy_tstat, "%.2f"), num(r.max_consecutive_losses, "%.1f"),
                   num(r.breadth, "%.0f%%"), num(r.profit_factor, "%.2f"), verdict(r)});
    }
    for (std::size_t i = 0; i < t.size(); ++i) {
        t[i].format().hide_border_left().hide_border_right();
        if (i > 0) t[i].format().hide_border_bottom();
        if (i != 1) t[i].format().hide_border_top();
    }
    t[0].format().font_style({tabulate::FontStyle::bold});
    for (std::size_t c = 2; c < 10; ++c)
        t.column(c).format().font_align(tabulate::FontAlign::right);
    std::cout << t << "\n";
    if (shown < rows.size())
        std::printf("showing %zu of %zu rows (%zu bad rows omitted; full table "
                    "in the testing CSV; --top 0 prints all)\n",
                    shown, rows.size(), rows.size() - shown);
    std::printf("verdict: %zu best, %zu of %zu strategies good, %zu of %zu _lo rows good "
                "(expectancy > 0 and t-stat >= %.2f; best = top %zu good base "
                "strategies by t-stat)\n",
                best, good, rows.size() - total_lo, good_lo, total_lo, min_tstat,
                BEST_TIER_N);
}
