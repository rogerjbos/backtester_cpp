// ============================================================================
//  clickhouse_load.cpp — ClickHouse read path via the official
//  clickhouse-cpp library (native protocol, port 9000; the Rust
//  clickhouse-rs client uses HTTP, port 8123 — same servers, different
//  door). Mirrors the READ path of the Rust src/clickhouse.rs:
//    get_universe_tickers()  — SELECT DISTINCT Ticker FROM univ WHERE batch=…
//                              (crypto: DISTINCT baseCurrency FROM equity.crypto)
//                              Called once per sub-batch: a combined name
//                              (LC, SC, MC, Micro, Stocks — the Rust
//                              UniverseConfig::DEFINITIONS in config.rs)
//                              gathers all its batches' tickers, and every
//                              frame is labelled with the name as passed,
//                              so summaries and score rows carry the
//                              combined label (the Rust universe_label).
//    build_price_query()     — both Rust variants. Testing: equities
//                              >= 1000 days from equity.usd (adjusted OHLC
//                              rounded to 2dp), crypto > 360 days from
//                              equity.crypto. Production: >= 250 / > 120
//                              days plus a recency filter. Tickers are
//                              processed in chunks of 500,
//                              ORDER BY Ticker, date
//    write_price_file()      — except the rows stream into Frames instead
//                              of a CSV file; the backtest runs in-process.
//  Servers, from the Rust ChConnectionType: Ace = 192.168.86.46,
//  Mini = 192.168.86.56, user "roger", database "equity", password from the
//  PG environment variable.
//  The INSERT path (insert_scores, below) ports the Rust
//  insert_score_dataframe: score rows into the `strategy` table on BOTH
//  servers, in batches of 1000.
//  Two further queries at the bottom serve the portfolio backtest
//  (portfolio.cpp): load_close_prices and load_universe_tickers, the
//  Rust portfolio binary's price and ticker-filter loads.
//
//  This is the only translation unit that includes the ClickHouse headers,
//  so it is the only file that recompiles when they change.
// ============================================================================

// Included at global scope — never include a header inside a namespace:
// every declaration in it (and in everything it includes) would be nested
// into that namespace, and the build explodes.
#include <clickhouse/client.h>

#include "clickhouse_load.h"

#include <algorithm>
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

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
        // price columns in equity.usd are Nullable, so toFloat64()/round()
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

// The Rust UniverseConfig::DEFINITIONS (src/config.rs): the combined
// universe names and the sub-batches each one loads. A name that is not
// a combined universe expands to itself, as in the Rust expand().
// (Verified against Ace's univ table on 2026-11-15: LC1 488 + LC2 497,
// SC1..SC4 442/498/506/502, MC1 394 + MC2 387, Micro1..Micro6
// 1088/1053/1130/1090/1072/1105. The batches are the old R job's RANDOM
// splits of each universe — Micro was split six ways — so Micro and
// Stocks take ALL six Micro batches; using only Micro1..4 silently
// dropped a random third of Micro. Fixed 2026-11-30 at Roger's
// direction, together with the Rust config and factor_models.)
std::vector<std::string> expand_universe(const std::string& univ) {
    static const std::pair<const char*, std::vector<std::string>> kDefinitions[] = {
        {"SC", {"SC1", "SC2", "SC3", "SC4"}},
        {"MC", {"MC1", "MC2"}},
        {"LC", {"LC1", "LC2"}},
        {"Micro", {"Micro1", "Micro2", "Micro3", "Micro4", "Micro5", "Micro6"}},
        {"Stocks", {"SC1", "SC2", "SC3", "SC4", "MC1", "MC2", "LC1", "LC2",
                    "Micro1", "Micro2", "Micro3", "Micro4", "Micro5", "Micro6"}},
        {"Crypto", {"Crypto"}},
    };
    for (const auto& [name, batches] : kDefinitions)
        if (univ == name) return batches;
    return {univ};
}

// The Rust build_price_query(), both modes. Production lowers the
// minimum-history requirement (equities 250 days, crypto 120) and adds a
// recency filter — the ticker's latest bar must be within 7 days of the
// table's newest, and only roughly the last year of bars is returned.
// String outputs are wrapped in toString(...) and the crypto price columns
// in toFloat64(...); the column helpers above handle the wrappers the
// server may still put around them (LowCardinality, Nullable).
std::string build_price_query(const std::string& univ, const std::string& ticker_list,
                              bool production) {
    if (univ == "Crypto") {
        const std::string min_days = production ? "120" : "360";
        const std::string date_filter =
            production
                ? " WHERE p.date >= subtractDays(now(), 252)"
                  " and u.maxdate >= subtractDays((select toDate(max(date)) from equity.crypto), 7)"
                : "";
        return "WITH univ AS ("
               " SELECT baseCurrency ticker, toDate(max(date)) maxdate"
               " FROM equity.crypto"
               " WHERE baseCurrency IN (" + ticker_list + ")"
               " group by ticker"
               " having count(date) > " + min_days +
               " and COUNT(*) * 2 - COUNT(high) - COUNT(low) = 0"
               " )"
               " SELECT toString(date(formatDateTime(p.date, '%Y-%m-%d %H:%i:%s'))) Date,"
               " toString(u.ticker) Ticker, 'Crypto' as Universe,"
               " toFloat64(open) AS Open, toFloat64(high) AS High, toFloat64(low) AS Low,"
               " toFloat64(close) AS Close, toFloat64(volume) AS Volume"
               " FROM equity.crypto p"
               " INNER JOIN univ u ON u.ticker = p.baseCurrency"
               + date_filter +
               " order by ticker, date";
    }
    const std::string min_days = production ? "250" : "1000";
    const std::string date_filter =
        production
            ? " WHERE p.date >= subtractDays(now(), 365)"
              " and m.maxdate >= subtractDays((select max(date(formatDateTime(date, '%Y-%m-%d %H:%i:%s'))) from equity.usd), 7)"
            : "";
    return "WITH mdate AS ("
           " SELECT symbol, max(date(formatDateTime(date, '%Y-%m-%d %H:%i:%s'))) AS maxdate"
           " FROM equity.usd p"
           " WHERE symbol IN (" + ticker_list + ")"
           " group by symbol"
           " having count(date) >= " + min_days +
           " and COUNT(*) * 2 - COUNT(adjHigh) - COUNT(adjLow) = 0"
           " )"
           " SELECT toString(date(formatDateTime(p.date, '%Y-%m-%d %H:%i:%s'))) Date"
           " , toString(symbol) AS Ticker"
           " , '" + univ + "' AS Universe"
           " , round(toFloat64(adjOpen), 2) AS Open"
           " , round(toFloat64(adjHigh), 2) AS High"
           " , round(toFloat64(adjLow), 2) AS Low"
           " , round(toFloat64(adjClose), 2) AS Close"
           " , toFloat64(adjVolume) AS Volume"
           " FROM equity.usd p"
           " INNER JOIN mdate m ON m.symbol = p.symbol"
           + date_filter +
           " order by Ticker, date";
}

}  // namespace

std::vector<Frame> load_frames_from_clickhouse(const std::string& univ,
                                               const std::string& host_which,
                                               bool production,
                                               bool data_quality) {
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
        .SetDefaultDatabase("equity");
    clickhouse::Client client(opts);

    // Mirror the Rust connect check in get_ch_client().
    client.Select("SELECT version()", [](const clickhouse::Block& block) {
        if (block.GetColumnCount() > 0 && block.GetRowCount() > 0) {
            std::printf("connected to ClickHouse, server version: %s\n",
                        column_string(block[0], 0, "version()").c_str());
        }
    });

    // get_universe_tickers(), once per sub-batch of the universe. The
    // price query below labels every row with the name as passed
    // ('LC', 'Stocks', ...), so the frames — and therefore the summary
    // rows and score rows built from them — carry the combined label.
    std::vector<std::string> tickers;
    const std::vector<std::string> batches = expand_universe(univ);
    for (const std::string& batch : batches) {
        const std::string ticker_query = batch == "Crypto"
            ? "SELECT DISTINCT toString(baseCurrency) AS Ticker FROM equity.crypto"
            : "SELECT DISTINCT toString(Ticker) AS Ticker FROM univ WHERE batch = '" + batch + "'";
        const std::size_t before = tickers.size();
        client.Select(ticker_query, [&tickers](const clickhouse::Block& block) {
            if (block.GetColumnCount() == 0) return;
            for (std::size_t r = 0; r < block.GetRowCount(); ++r)
                tickers.push_back(column_string(block[0], r, "Ticker"));
        });
        std::printf("universe %s: %zu tickers\n", batch.c_str(), tickers.size() - before);
    }
    if (batches.size() > 1)
        std::printf("universe %s: %zu tickers total\n", univ.c_str(), tickers.size());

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
        const std::string query = build_price_query(univ, ticker_list, production);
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

    // Data-quality screen (2026-11-16): drop tickers whose price data
    // would sway the results — see data_quality_reason in backtester.h.
    // The scale and range checks are skipped for Crypto (sub-$0.10
    // bases with 100x runs are legitimate there, and crypto has no split
    // adjustment); structural and spike checks apply to every universe.
    if (data_quality) {
        const bool apply_scale = univ != "Crypto";
        std::vector<Frame> kept;
        kept.reserve(frames.size());
        std::size_t n_structural = 0, n_spike = 0, n_scale = 0, n_range = 0;
        std::vector<std::string> dropped_names;
        for (auto& f : frames) {
            const std::string reason = data_quality_reason(f, apply_scale);
            if (reason.empty()) {
                kept.push_back(std::move(f));
                continue;
            }
            if (reason == "structural") ++n_structural;
            else if (reason == "spike") ++n_spike;
            else if (reason == "scale") ++n_scale;
            else ++n_range;
            if (dropped_names.size() < 10)
                dropped_names.push_back(f.ticker + " (" + reason + ")");
        }
        std::printf("data quality: dropped %zu of %zu ticker(s) — "
                    "%zu structural, %zu spike, %zu scale, %zu range\n",
                    frames.size() - kept.size(), frames.size(),
                    n_structural, n_spike, n_scale, n_range);
        if (!dropped_names.empty()) {
            std::printf("  dropped:");
            for (const std::string& d : dropped_names) std::printf(" %s", d.c_str());
            std::printf("\n");
        }
        frames = std::move(kept);
    }
    return frames;
}

// ---------------------------------------------------------------------------
//  load_frames_intraday — intraday v1 (2026-12-07). One query over
//  equity.usd_5min for the explicit ticker list; frames built in the
//  same streaming style as load_frames_from_clickhouse. The table's ts
//  column is DateTime64(3, 'America/New_York'), so formatDateTime
//  renders NY wall time directly. bar_minutes = 60 resamples to
//  clock-hour bars in the query (see the query construction below).
// ---------------------------------------------------------------------------
std::vector<Frame> load_frames_intraday(const std::vector<std::string>& tickers,
                                        const std::string& host_which,
                                        std::size_t min_bars,
                                        int bar_minutes) {
    const char* password = std::getenv("PG");
    if (!password) {
        std::fprintf(stderr, "PG environment variable is not set (the Rust code requires it too)\n");
        std::exit(1);
    }
    const std::string host = ch_host_for(host_which);

    clickhouse::ClientOptions opts;
    opts.SetHost(host)
        .SetPort(9000)
        .SetUser("roger")
        .SetPassword(password)
        .SetDefaultDatabase("equity");
    clickhouse::Client client(opts);

    client.Select("SELECT version()", [](const clickhouse::Block& block) {
        if (block.GetColumnCount() > 0 && block.GetRowCount() > 0) {
            std::printf("connected to ClickHouse, server version: %s\n",
                        column_string(block[0], 0, "version()").c_str());
        }
    });

    std::string ticker_list;
    for (std::size_t t = 0; t < tickers.size(); ++t) {
        if (t) ticker_list += ",";
        ticker_list += "'" + tickers[t] + "'";
    }
    // bar_minutes = 60 resamples to clock-hour bars in the query itself
    // (no second table to maintain): the 09:00 bucket holds the
    // 09:30-10:00 half hour, then the 10..15 buckets run to the 16:00
    // close — 7 bars per session. ts keeps its America/New_York
    // timezone through toStartOfHour, so formatDateTime still renders
    // NY wall time.
    const std::string query =
        bar_minutes == 60
            ? "SELECT formatDateTime(toStartOfHour(ts), '%Y-%m-%d %H:%i:%S') AS Dt,"
              " toString(symbol) AS Ticker, 'INTRADAY60' AS Universe,"
              " toFloat64(argMin(open, ts)) AS Open, toFloat64(max(high)) AS High,"
              " toFloat64(min(low)) AS Low, toFloat64(argMax(close, ts)) AS Close,"
              " toFloat64(sum(volume)) AS Volume"
              " FROM equity.usd_5min"
              " WHERE symbol IN (" + ticker_list + ")"
              " GROUP BY symbol, toStartOfHour(ts)"
              " ORDER BY symbol, toStartOfHour(ts)"
            : "SELECT formatDateTime(ts, '%Y-%m-%d %H:%i:%S') AS Dt,"
              " toString(symbol) AS Ticker, 'INTRADAY5' AS Universe,"
              " toFloat64(open) AS Open, toFloat64(high) AS High,"
              " toFloat64(low) AS Low, toFloat64(close) AS Close,"
              " toFloat64(volume) AS Volume"
              " FROM equity.usd_5min"
              " WHERE symbol IN (" + ticker_list + ")"
              " ORDER BY symbol, ts";

    std::vector<Frame> frames;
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
            f.date.push_back(column_string(block[0], r, "Dt"));
            f.open.push_back(column_float(block[3], r, "Open"));
            f.high.push_back(column_float(block[4], r, "High"));
            f.low.push_back(column_float(block[5], r, "Low"));
            f.close.push_back(column_float(block[6], r, "Close"));
            f.volume.push_back(column_float(block[7], r, "Volume"));
        }
    });

    // Min-bars filter + structural/spike quality screen (apply_scale =
    // false: no scale/range checks on raw intraday prices, and no
    // factor-flip rebase anywhere on this path).
    std::vector<Frame> kept;
    for (auto& f : frames) {
        if (f.size() < min_bars) {
            std::printf("intraday: dropped %s — only %zu bars (< %zu)\n",
                        f.ticker.c_str(), f.size(), min_bars);
            continue;
        }
        const std::string reason = data_quality_reason(f, false);
        if (!reason.empty()) {
            std::printf("intraday: dropped %s — data quality (%s)\n",
                        f.ticker.c_str(), reason.c_str());
            continue;
        }
        std::printf("intraday: %s — %zu bars, %s .. %s\n", f.ticker.c_str(),
                    f.size(), f.date.front().c_str(), f.date.back().c_str());
        kept.push_back(std::move(f));
    }
    return kept;
}

// ---------------------------------------------------------------------------
//  intraday_all_tickers — resolve `--tickers ALL` (--freq 5min only) to
//  every symbol in equity.usd_5min. Same connection pattern as
//  load_frames_intraday: PG env password, ch_host_for host mapping,
//  native protocol on port 9000, database equity.
// ---------------------------------------------------------------------------
std::vector<std::string> intraday_all_tickers(const std::string& host_which) {
    const char* password = std::getenv("PG");
    if (!password) {
        std::fprintf(stderr, "PG environment variable is not set (the Rust code requires it too)\n");
        std::exit(1);
    }
    const std::string host = ch_host_for(host_which);

    clickhouse::ClientOptions opts;
    opts.SetHost(host)
        .SetPort(9000)
        .SetUser("roger")
        .SetPassword(password)
        .SetDefaultDatabase("equity");
    clickhouse::Client client(opts);

    std::vector<std::string> symbols;
    client.Select("SELECT DISTINCT toString(symbol) AS Symbol"
                  " FROM equity.usd_5min ORDER BY symbol",
                  [&symbols](const clickhouse::Block& block) {
                      if (block.GetColumnCount() == 0) return;
                      for (std::size_t r = 0; r < block.GetRowCount(); ++r)
                          symbols.push_back(column_string(block[0], r, "Symbol"));
                  });
    return symbols;
}

namespace {

// --- New York midnight -> epoch milliseconds -------------------------------
// The Rust insert converts each score date (a plain calendar date) to the
// epoch ms of midnight America/New_York that day. US transitions happen at
// 2 a.m., so midnight on the spring-forward day is still EST and midnight
// on the fall-back day is still EDT — hence the asymmetric bounds below:
// EDT (UTC-4) from the day AFTER the second Sunday of March through the
// first Sunday of November itself, EST (UTC-5) otherwise. (Verified
// against a tz database for every day of 2024–2026.)

// Days since 1970-01-01 (Howard Hinnant's days_from_civil algorithm).
long long days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<long long>(doe) - 719468;
}

// Day-of-month of the n-th `weekday` (0 = Sunday) of a month.
int nth_weekday_of_month(int y, int m, int weekday, int n) {
    const long long first = days_from_civil(y, m, 1);
    const int wd_first = static_cast<int>((first + 4) % 7);  // 1970-01-01 = Thursday
    return 1 + (weekday - wd_first + 7) % 7 + 7 * (n - 1);
}

bool ny_is_dst(int y, int m, int d) {  // as of midnight that day
    if (m < 3 || m > 11) return false;
    if (m > 3 && m < 11) return true;
    if (m == 3) return d > nth_weekday_of_month(y, 3, 0, 2);    // after 2nd Sun of March
    return d <= nth_weekday_of_month(y, 11, 0, 1);              // through 1st Sun of November
}

long long ny_midnight_ms(const std::string& date) {
    int y = 0, m = 0, d = 0;
    if (std::sscanf(date.c_str(), "%d-%d-%d", &y, &m, &d) != 3)
        throw std::runtime_error("bad score date: " + date);
    const long long days = days_from_civil(y, m, d);
    const long long offset_hours = ny_is_dst(y, m, d) ? 4 : 5;
    return (days * 86400 + offset_hours * 3600) * 1000;
}

}  // namespace

// ---------------------------------------------------------------------------
//  insert_scores — the port of the Rust insert_score_dataframe(). Both
//  servers, batches of 1000, values always present (the Rust code wraps
//  every field in Some(...), matching the table's Nullable columns).
//
//  The date column MUST be ColumnDateTime64(3), not ColumnInt64. The
//  table's `date` is DateTime64(3); a plain Int64 column in a native-
//  protocol insert is treated as a DateTime in SECONDS and scaled up to
//  milliseconds, which saturates every value at the DateTime64 maximum
//  (9999-12-31) — collapsing the (date, universe, ticker) key to one row
//  per ticker when ReplacingMergeTree merges. (The Rust code inserts the
//  same millisecond integers as SQL literals in a VALUES string, where
//  the server parses them as ticks directly, so it never hit this.)
//  Proven locally on 2026-11-15 against the production DDL: 2,500 unique
//  keys sent as ColumnInt64 landed as 100 rows all dated 9999-12-31.
// ---------------------------------------------------------------------------
void insert_scores(const std::vector<ScoreRow>& rows) {
    if (rows.empty()) {
        std::printf("No observations: skipping insert.\n");
        return;
    }
    const char* password = std::getenv("PG");
    if (!password) {
        std::fprintf(stderr, "PG environment variable is not set (the Rust code requires it too)\n");
        std::exit(1);
    }

    // The metric columns, in table order.
    static constexpr double StrategyMetrics::* kMetricFields[10] = {
        &StrategyMetrics::risk_reward, &StrategyMetrics::sharpe_ratio,
        &StrategyMetrics::sortino_ratio, &StrategyMetrics::max_drawdown,
        &StrategyMetrics::calmar_ratio, &StrategyMetrics::win_loss_ratio,
        &StrategyMetrics::recovery_factor, &StrategyMetrics::profit_per_trade,
        &StrategyMetrics::expectancy, &StrategyMetrics::profit_factor};
    static const char* kMetricNames[10] = {
        "risk_reward", "sharpe_ratio", "sortino_ratio", "max_drawdown",
        "calmar_ratio", "win_loss_ratio", "recovery_factor", "profit_per_trade",
        "expectancy", "profit_factor"};

    // The distinct universes in this run (normally exactly one), for the
    // post-insert verification below.
    std::vector<std::string> universes;
    for (const ScoreRow& r : rows)
        if (std::find(universes.begin(), universes.end(), r.universe) == universes.end())
            universes.push_back(r.universe);

    const std::pair<const char*, const char*> servers[] = {
        {"192.168.86.46", "ace"}, {"192.168.86.56", "mimi"}};
    for (const auto& [host, name] : servers) {
        try {
            clickhouse::ClientOptions opts;
            opts.SetHost(host)
                .SetPort(9000)
                .SetUser("roger")
                .SetPassword(password)
                .SetDefaultDatabase("equity");
            clickhouse::Client client(opts);

            const std::size_t batch_size = 1000;
            for (std::size_t begin = 0; begin < rows.size(); begin += batch_size) {
                const std::size_t end = std::min(begin + batch_size, rows.size());
                auto c_date = std::make_shared<clickhouse::ColumnDateTime64>(3);
                auto c_universe = std::make_shared<clickhouse::ColumnString>();
                auto c_ticker = std::make_shared<clickhouse::ColumnString>();
                auto c_side = std::make_shared<clickhouse::ColumnNullableT<clickhouse::ColumnInt64>>();
                auto c_buys = std::make_shared<clickhouse::ColumnNullableT<clickhouse::ColumnInt64>>();
                auto c_sells = std::make_shared<clickhouse::ColumnNullableT<clickhouse::ColumnInt64>>();
                std::shared_ptr<clickhouse::ColumnNullableT<clickhouse::ColumnFloat64>> c_metrics[10];
                for (auto& c : c_metrics)
                    c = std::make_shared<clickhouse::ColumnNullableT<clickhouse::ColumnFloat64>>();

                for (std::size_t i = begin; i < end; ++i) {
                    const ScoreRow& r = rows[i];
                    c_date->Append(ny_midnight_ms(r.date));
                    c_universe->Append(r.universe);
                    c_ticker->Append(r.ticker);
                    c_side->Append(std::optional<long long>(r.side));
                    c_buys->Append(std::optional<long long>(r.buys));
                    c_sells->Append(std::optional<long long>(r.sells));
                    for (int k = 0; k < 10; ++k)
                        c_metrics[k]->Append(std::optional<double>(r.metrics.*kMetricFields[k]));
                }

                clickhouse::Block block;
                block.AppendColumn("date", c_date);
                block.AppendColumn("universe", c_universe);
                block.AppendColumn("ticker", c_ticker);
                block.AppendColumn("side", c_side);
                block.AppendColumn("buys", c_buys);
                block.AppendColumn("sells", c_sells);
                for (int k = 0; k < 10; ++k) block.AppendColumn(kMetricNames[k], c_metrics[k]);
                client.Insert("strategy", block);
            }
            std::printf("Successfully inserted %zu rows into ClickHouse %s\n", rows.size(), name);

            // Verify what the table actually holds for this run's
            // universe(s) after the insert — deduplicated (FINAL), with
            // the stored date range. A date-handling failure like the
            // 9999-12-31 saturation is impossible to miss in this line.
            for (const std::string& u : universes) {
                std::string esc;
                for (const char ch : u) esc += (ch == '\'') ? "''" : std::string(1, ch);
                const std::string q =
                    "SELECT count(), toString(min(date)), toString(max(date))"
                    " FROM strategy FINAL WHERE universe = '" + esc + "'";
                client.Select(q, [&u, &name](const clickhouse::Block& block) {
                    if (block.GetRowCount() == 0) return;
                    std::printf("verify %s: strategy holds %llu row(s) for universe %s, "
                                "dates %s .. %s\n",
                                name,
                                (unsigned long long)block[0]
                                    ->As<clickhouse::ColumnUInt64>()
                                    ->At(0),
                                u.c_str(),
                                column_string(block[1], 0, "min(date)").c_str(),
                                column_string(block[2], 0, "max(date)").c_str());
                });
            }
        } catch (const std::exception& e) {
            std::fprintf(stderr, "Failed to insert into ClickHouse %s: %s\n", name, e.what());
        }
    }
}

// ---------------------------------------------------------------------------
//  Portfolio-backtest queries — the Rust portfolio binary's
//  load_price_data_native and load_universe_tickers, over the same
//  native-protocol connection as the read path above.
// ---------------------------------------------------------------------------
namespace {

clickhouse::ClientOptions pf_client_options(const std::string& host_which) {
    const char* password = std::getenv("PG");
    if (!password) {
        std::fprintf(stderr, "PG environment variable is not set (the Rust code requires it too)\n");
        std::exit(1);
    }
    clickhouse::ClientOptions opts;
    opts.SetHost(ch_host_for(host_which))
        .SetPort(9000)
        .SetUser("roger")
        .SetPassword(password)
        .SetDefaultDatabase("equity");
    return opts;
}

std::string sql_escape(std::string v) {
    std::string out;
    for (const char c : v) {
        if (c == '\'') out += "''";
        else out += c;
    }
    return out;
}

std::string upper_of(std::string v) {
    for (char& c : v)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return v;
}

}  // namespace

std::map<std::string, std::map<std::string, double>> load_close_prices(
    const std::vector<std::string>& tickers, bool crypto,
    const std::string& host_which, bool spike_guard) {
    std::string ticker_list;
    for (std::size_t i = 0; i < tickers.size(); ++i) {
        if (i) ticker_list += ",";
        ticker_list += "'" + sql_escape(tickers[i]) + "'";
    }
    const std::string query =
        crypto
            ? "SELECT formatDateTime(date, '%Y-%m-%d') AS date, baseCurrency AS ticker, "
              "max(close) AS close FROM equity.crypto FINAL "
              "WHERE baseCurrency IN (" + ticker_list + ") "
              "GROUP BY date, baseCurrency ORDER BY ticker, date"
            : "SELECT formatDateTime(date, '%Y-%m-%d') AS date, symbol AS ticker, "
              "max(adjClose) AS adj_close, max(close) AS raw_close, "
              "max(splitFactor) AS split_factor, max(divCash) AS div_cash "
              "FROM equity.usd FINAL "
              "WHERE symbol IN (" + ticker_list + ") "
              "GROUP BY date, symbol ORDER BY ticker, date";

    struct PriceRow {
        double adj, close, split, div;
    };
    clickhouse::Client client(pf_client_options(host_which));
    std::map<std::string, std::map<std::string, PriceRow>> rows;
    client.Select(query, [&rows, crypto](const clickhouse::Block& block) {
        if (block.GetRowCount() == 0) return;
        for (std::size_t r = 0; r < block.GetRowCount(); ++r) {
            const std::string date = column_string(block[0], r, "date");
            const std::string ticker = column_string(block[1], r, "ticker");
            const double adj = column_float(block[2], r, "close");
            if (std::isnan(adj)) continue;
            PriceRow row{adj, adj, 1.0, 0.0};
            if (!crypto) {
                row.close = column_float(block[3], r, "raw_close");
                row.split = column_float(block[4], r, "split_factor");
                row.div = column_float(block[5], r, "div_cash");
            }
            rows[ticker][date] = row;
        }
    });
    std::map<std::string, std::map<std::string, double>> out;
    std::size_t dropped = 0, drop_tickers = 0, flips = 0, flip_tickers = 0;
    for (auto& [ticker, by_date] : rows) {
        // std::map<std::string> orders YYYY-MM-DD dates chronologically.
        std::vector<std::pair<std::string, double>> pairs;
        pairs.reserve(by_date.size());
        for (const auto& [date, row] : by_date) pairs.push_back({date, row.adj});
        if (spike_guard) {
            const std::size_t d = drop_isolated_spikes(pairs, 2.0);
            if (d > 0) {
                dropped += d;
                ++drop_tickers;
            }
        }
        std::vector<double> adj, close, split, div;
        adj.reserve(pairs.size());
        close.reserve(pairs.size());
        split.reserve(pairs.size());
        div.reserve(pairs.size());
        for (const auto& [date, a] : pairs) {
            const PriceRow& row = by_date[date];
            adj.push_back(a);
            close.push_back(row.close);
            split.push_back(row.split);
            div.push_back(row.div);
        }
        if (spike_guard && !crypto) {
            const std::size_t f = rebase_factor_flips(adj, close, split, div, 2.0);
            if (f > 0) {
                flips += f;
                ++flip_tickers;
            }
        }
        for (std::size_t i = 0; i < pairs.size(); ++i)
            out[pairs[i].first][ticker] = adj[i];
    }
    if (spike_guard && (dropped > 0 || flips > 0))
        std::printf("spike guard (2x): dropped %zu isolated one-day print(s) "
                    "across %zu ticker(s); rebased %zu adjustment-factor "
                    "flip(s) across %zu ticker(s)\n",
                    dropped, drop_tickers, flips, flip_tickers);
    return out;
}

std::optional<std::vector<std::string>> load_universe_tickers(
    const std::string& universe, const std::string& sector,
    const std::string& host_which) {
    const std::string univ_up = upper_of(universe);
    if (univ_up == "CRYPTO") return std::nullopt;

    std::string code;
    if (univ_up == "LC1" || univ_up == "LC") code = "LC";
    else if (univ_up == "MC1" || univ_up == "MC") code = "MC";
    else if (univ_up == "SC1" || univ_up == "SC") code = "SC";
    if (code.empty() && sector.empty()) return std::nullopt;

    std::string where;
    if (!code.empty()) where = "univ = '" + code + "'";
    if (!sector.empty() && upper_of(sector) != "ALL") {
        if (!where.empty()) where += " AND ";
        where += "sector = '" + sql_escape(sector) + "'";
    }
    const std::string query =
        "SELECT ticker FROM ("
        " SELECT f.Ticker AS ticker, u.univ AS univ, f.sector AS sector,"
        " ROW_NUMBER() OVER (PARTITION BY f.Ticker ORDER BY CASE u.univ"
        " WHEN 'LC' THEN 1 WHEN 'MC' THEN 2 WHEN 'SC' THEN 3 WHEN 'Micro' THEN 4"
        " ELSE 5 END) AS rn"
        " FROM equity.univ u JOIN equity.fundamentals_list f ON f.Ticker = u.Ticker"
        " ) WHERE rn = 1 AND " + where;

    clickhouse::Client client(pf_client_options(host_which));
    std::vector<std::string> out;
    client.Select(query, [&out](const clickhouse::Block& block) {
        for (std::size_t r = 0; r < block.GetRowCount(); ++r)
            out.push_back(upper_of(column_string(block[0], r, "ticker")));
    });
    std::printf("universe filter matched %zu ticker(s)\n", out.size());
    return out;
}
