// ============================================================================
//  main.cpp — entry point and argument parsing. (Counterpart of main.rs.)
//
//    backtester                              synthetic demo
//    backtester --ch-universe LC1            backtest a universe from
//                                            ClickHouse (Ace by default)
//    backtester --ch-universe Crypto --host mini
//    backtester --write-demo                 write the demo series to
//                                            demo_prices.csv (for feeding
//                                            the Rust backtester)
//
//  Mode: a ClickHouse run is a TESTING run unless --production is given,
//  mirroring the Rust mode flag. Production selects the production price
//  queries (shorter minimum history plus a recency filter — see
//  clickhouse_load.cpp). Score insertion follows the Rust backtester
//  exactly: in production mode score() always runs, so a production run
//  INSERTS BY DEFAULT; --no-insert makes it a dry run. A production
//  insert writes only the most recent date's score rows (the stored
//  history is already in the table); --insert-all-dates writes the
//  full window instead. Testing mode
//  "generates a summary but doesn't insert scores", so testing runs
//  never write, with or without flags. (--insert-scores is still
//  accepted for compatibility with older command lines; it changes
//  nothing — the mode decides.)
//    backtester --ch-universe LC1 --production            full pipeline
//    backtester --ch-universe LC1 --production --no-insert   dry run
//
//  Combined universes: --ch-universe takes a combined name too — LC
//  loads LC1 + LC2, SC loads SC1..SC4, MC loads MC1 + MC2, Micro loads
//  Micro1..Micro4, Stocks loads all twelve batches — and the run's
//  summary rows and score rows are labelled with the combined name,
//  as in the Rust backtester (its universe_label). A production LC
//  run is therefore:
//    backtester --ch-universe LC --production             full pipeline
//
//  Scoring (mirrors the Rust score() + insert_score_dataframe): with a
//  ClickHouse run, signal decisions are aggregated into score rows using
//  the strategies' historical testing metrics. The testing file defaults
//  to final/stocks_testing.csv (final/crypto_testing.csv for Crypto);
//  --testing-file overrides it. On a production run the rows are written
//  to the `strategy` table on BOTH Ace and Mini unless --no-insert is
//  given; on a testing run they are only printed.
//
//  Summary stage (based on the Rust summary_performance()): in a
//  ClickHouse run the testing file is written BY DEFAULT — the run's
//  approach-2 per-ticker metrics are averaged by strategy into
//  final/{tag}_testing.csv (--testing-out overrides the path), and
//  scoring then reads the file just written. Each strategy yields two summary rows:
//  the plain name (long/short) and "<name>_lo" (approach 2 over the
//  long trades only). --no-write-testing skips the write (scoring
//  falls back to the existing file); --write-testing remains accepted
//  for symmetry.
//    backtester --ch-universe LC1                          full pipeline
//    backtester --ch-universe LC1 --no-write-testing       keep old file
//
//  Strategy selection (2026-11-16): a production run executes only
//  the registry entries flagged production — the verdict-good set
//  implemented in strategies/proprietary.cpp (41 of 151 today) — while
//  a testing run executes the whole registry. --only name1,name2 (or
//  --only @file, one name per line) restricts a run to a named subset,
//  e.g. the handful of signals being refactored; it applies after the
//  production filter, so it can narrow a production run but never add
//  a non-good signal to one. Names are validated before any data is
//  loaded, so a typo fails in seconds. The demo always runs the full
//  registry.
//
//  Signal gating (2026-11-29; no Rust counterpart): --gate NAME runs
//  every selected strategy with its buys ANDed against the named
//  strategy's buys — an entry fires only on a bar where the gate also
//  buys; sells are never gated. Testing-only (rejected with
//  --production and in portfolio mode). Gated strategies are renamed
//  "<name>+g_<gate>" in every output, so gated results can never be
//  mistaken for ungated ones.
//
//  Data quality (2026-11-16; no Rust counterpart): the loader screens
//  every ticker with data_quality_reason() — structurally impossible
//  bars, isolated reverting spikes, and penny-name scale absurdities —
//  and drops the failures before backtesting, printing the counts by
//  reason and the first few names. --no-data-quality skips the screen
//  (e.g. to A/B a universe against an earlier unfiltered run).
//
//  Backtests run in parallel across tickers on a thread pool
//  (--threads N; default = all cores). Results are identical to a
//  sequential run — only the wall-clock time changes.
//
//  The printed summary table is based on approach 2 and ends with a
//  verdict column: a strategy is "good" when its mean approach-2
//  expectancy is positive and its mean expectancy t-stat is at least
//  2.0 (--min-tstat raises or lowers that bar). The summary is sorted
//  good-first, then by profit factor, so the good rows sit at the top
//  of the table and the testing file.
//
//  Portfolio mode (--portfolio; the Rust portfolio_backtest binary):
//  reads decision files from a testing run's folder
//  (output/testing_<universe>_<date>, or output_crypto for Crypto;
//  --signal-date names the date, --signal-folder a full path), loads
//  closes from ClickHouse, and trades the signals as one equal-weight
//  portfolio with a stop-loss and next-day execution — see
//  portfolio.h. The main run can produce the decision files:
//  --write-decisions writes one {ticker}_{strategy}_decisions.csv per
//  ticker/strategy after a ClickHouse run into that same default
//  folder (stamped with today's date), so an LC run and an SC run on
//  the same day land in different folders and survive side by side;
//  --decisions-dir <dir> overrides the folder. Either way the layout
//  is the one the portfolio mode reads.
//
//  Per-ticker output prints each strategy's metrics table; the
//  decisions lists (every signal date) print only with --verbose —
//  on a universe run they otherwise bury the tables. The demo always
//  shows them.
// ============================================================================

#include "backtester.h"
#include "clickhouse_load.h"
#include "portfolio.h"
#include "strategies/registry.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <ctime>
#include <set>
#include <cstdlib>
#include <exception>
#include <string>
#include <thread>
#include <vector>

namespace {

// Split a comma-separated option value, trimming whitespace; tickers
// are uppercased (the decision reader matches tickers uppercased).
std::vector<std::string> split_list(const std::string& v, bool upper) {
    std::vector<std::string> out;
    std::string cur;
    const auto push = [&out, upper](std::string tok) {
        const std::size_t b = tok.find_first_not_of(" \t\r\n");
        if (b == std::string::npos) return;
        const std::size_t e = tok.find_last_not_of(" \t\r\n");
        tok = tok.substr(b, e - b + 1);
        if (upper)
            for (char& c : tok)
                if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        out.push_back(tok);
    };
    for (const char c : v) {
        if (c == ',') { push(cur); cur.clear(); }
        else cur += c;
    }
    push(cur);
    return out;
}

// "YYYYMMDD" for today, local time — the date stamp in the default
// decisions folder name (output/testing_<universe>_<date>).
std::string today_stamp() {
    const std::time_t t =
        std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm tm{};
    localtime_r(&t, &tm);
    char buf[64];
    std::snprintf(buf, sizeof buf, "%04d%02d%02d", tm.tm_year + 1900,
                  tm.tm_mon + 1, tm.tm_mday);
    return buf;
}

}  // namespace

int main(int argc, char** argv) {
    std::string ch_universe, ch_host = "ace", testing_file, testing_out;
    std::string only_csv;       // --only: strategy subset for this run
    std::string gate_name;      // --gate: buys must coincide with this strategy's buys
    // Portfolio mode (the Rust portfolio_backtest binary's options).
    bool portfolio_mode = false, accounting_reports = false;
    bool rebalance = false, oneline = false;
    std::string signal_date, signal_folder, start_date, priority_strategy;
    std::string sector, prefix = "portfolio", signals_csv, tickers_csv;
    std::string decisions_dir;  // --decisions-dir: write decision files
    bool write_decisions = false;  // --write-decisions: default folder
    int portfolio_size = 20, lookback_days = 1, min_buy_signals = 1;
    int vote_threshold = 0;  // --vote N: ensemble voting (0 = off)
    int vote_exit_threshold = 0;  // --vote-exit N: exit votes (0 = same as --vote)
    bool vote_events = false;  // --vote-events: count fresh signal events only
    bool vote_net = false;     // --vote-net: qualify on buy votes minus sell votes
    int stale_exit_days = 5;  // --stale-exit-days N: exit after N unchanged closes (0 = off)
    double stop_loss = 0.10, commission = 0.50, rebalance_threshold = 0.10;
    double initial_cash = 10000.0;
    bool write_demo = false, no_insert = false, production = false;
    bool insert_all_dates = false;  // --insert-all-dates: full-window insert
    bool write_testing = true;  // the summary stage runs by default
    bool no_data_quality = false;  // --no-data-quality: skip the loader screen
    bool no_spike_guard = false;   // --no-spike-guard: keep one-day price prints
    unsigned threads = 0;       // 0 = all cores
    double min_tstat = 2.0;     // verdict bar for the summary table
    bool verbose = false;       // --verbose: print per-strategy decisions
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--write-demo") write_demo = true;
        else if (arg == "--verbose") verbose = true;
        else if (arg == "--production") production = true;
        else if (arg == "--no-insert") no_insert = true;
        else if (arg == "--insert-all-dates") insert_all_dates = true;
        else if (arg == "--no-data-quality") no_data_quality = true;
        else if (arg == "--no-spike-guard") no_spike_guard = true;
        else if (arg == "--insert-scores") { /* legacy no-op: the mode decides */ }
        else if (arg == "--threads" && i + 1 < argc)
            threads = static_cast<unsigned>(std::strtoul(argv[++i], nullptr, 10));
        else if (arg == "--min-tstat" && i + 1 < argc)
            min_tstat = std::strtod(argv[++i], nullptr);
        else if (arg == "--write-testing") write_testing = true;
        else if (arg == "--no-write-testing") write_testing = false;
        else if (arg == "--only" && i + 1 < argc) only_csv = argv[++i];
        else if (arg == "--gate" && i + 1 < argc) gate_name = argv[++i];
        else if (arg == "--portfolio") portfolio_mode = true;
        else if (arg == "--accounting-reports") accounting_reports = true;
        else if (arg == "--rebalance") rebalance = true;
        else if (arg == "--oneline") oneline = true;
        else if (arg == "--signal-date" && i + 1 < argc) signal_date = argv[++i];
        else if (arg == "--signal-folder" && i + 1 < argc) signal_folder = argv[++i];
        else if (arg == "--start-date" && i + 1 < argc) start_date = argv[++i];
        else if (arg == "--priority-strategy" && i + 1 < argc) priority_strategy = argv[++i];
        else if (arg == "--sector" && i + 1 < argc) sector = argv[++i];
        else if (arg == "--prefix" && i + 1 < argc) prefix = argv[++i];
        else if (arg == "--signals" && i + 1 < argc) signals_csv = argv[++i];
        else if (arg == "--tickers" && i + 1 < argc) tickers_csv = argv[++i];
        else if (arg == "--decisions-dir" && i + 1 < argc) decisions_dir = argv[++i];
        else if (arg == "--write-decisions") write_decisions = true;
        else if (arg == "--portfolio-size" && i + 1 < argc)
            portfolio_size = std::atoi(argv[++i]);
        else if (arg == "--lookback-days" && i + 1 < argc)
            lookback_days = std::atoi(argv[++i]);
        else if (arg == "--min-buy-signals" && i + 1 < argc)
            min_buy_signals = std::atoi(argv[++i]);
        else if (arg == "--vote" && i + 1 < argc)
            vote_threshold = std::atoi(argv[++i]);
        else if (arg == "--vote-exit" && i + 1 < argc)
            vote_exit_threshold = std::atoi(argv[++i]);
        else if (arg == "--vote-events") vote_events = true;
        else if (arg == "--vote-net") vote_net = true;
        else if (arg == "--stop-loss" && i + 1 < argc)
            stop_loss = std::strtod(argv[++i], nullptr);
        else if (arg == "--stale-exit-days" && i + 1 < argc)
            stale_exit_days = std::atoi(argv[++i]);
        else if (arg == "--commission" && i + 1 < argc)
            commission = std::strtod(argv[++i], nullptr);
        else if (arg == "--rebalance-threshold" && i + 1 < argc)
            rebalance_threshold = std::strtod(argv[++i], nullptr);
        else if (arg == "--initial-cash" && i + 1 < argc)
            initial_cash = std::strtod(argv[++i], nullptr);
        else if (arg == "--ch-universe" && i + 1 < argc) ch_universe = argv[++i];
        else if (arg == "--host" && i + 1 < argc) ch_host = argv[++i];
        else if (arg == "--testing-file" && i + 1 < argc) testing_file = argv[++i];
        else if (arg == "--testing-out" && i + 1 < argc) { testing_out = argv[++i]; write_testing = true; }
        else {
            std::fprintf(stderr, "unknown or incomplete option: %s\n", arg.c_str());
            return 1;
        }
    }

    // Score insertion is decided by the mode alone, as in the Rust
    // backtester: production runs insert unless --no-insert is given;
    // testing runs never insert.
    const bool inserting = production && !no_insert;

    if (portfolio_mode && !gate_name.empty()) {
        std::fprintf(stderr, "error: --gate applies to universe backtest "
                             "runs, not portfolio mode\n");
        return 1;
    }

    if (portfolio_mode) {
        // The Rust portfolio_backtest binary: trade a testing run's
        // decision files as one portfolio. The universe comes from
        // --ch-universe (it selects the price table and the output vs
        // output_crypto folder), the server from --host.
        if (ch_universe.empty()) {
            std::fprintf(stderr, "--portfolio needs --ch-universe <name>\n");
            return 1;
        }
        if (priority_strategy.empty() && vote_threshold <= 0) {
            std::fprintf(stderr,
                         "--portfolio needs --priority-strategy <name> "
                         "(or --vote <n> for ensemble voting)\n");
            return 1;
        }
        if (vote_exit_threshold > 0 && vote_threshold <= 0) {
            std::fprintf(stderr, "--vote-exit needs --vote <n>\n");
            return 1;
        }
        if (vote_net && vote_threshold <= 0) {
            std::fprintf(stderr, "--vote-net needs --vote <n>\n");
            return 1;
        }
        const bool crypto = ch_universe == "Crypto";
        std::string folder = signal_folder;
        if (folder.empty()) {
            if (signal_date.empty()) {
                std::fprintf(stderr,
                             "--portfolio needs --signal-date <yyyymmdd> or "
                             "--signal-folder <path>\n");
                return 1;
            }
            folder = std::string(crypto ? "output_crypto" : "output") +
                     "/testing_" + ch_universe + "_" + signal_date;
        }
        std::printf("portfolio backtest: signals from %s\n", folder.c_str());
        try {
            // Ticker filter: --tickers intersected with the universe /
            // sector filter, as in the Rust binary's main.
            std::optional<std::vector<std::string>> univ_filter =
                load_universe_tickers(ch_universe, sector, ch_host);
            std::optional<std::vector<std::string>> filter;
            if (!tickers_csv.empty()) {
                std::vector<std::string> explicit_filter =
                    split_list(tickers_csv, true);
                if (univ_filter) {
                    const std::set<std::string> univ_set(univ_filter->begin(),
                                                         univ_filter->end());
                    std::vector<std::string> both;
                    for (const std::string& t : explicit_filter)
                        if (univ_set.count(t)) both.push_back(t);
                    filter = both;
                } else {
                    filter = explicit_filter;
                }
            } else if (univ_filter) {
                filter = univ_filter;
            }
            std::optional<std::vector<std::string>> signal_list;
            if (!signals_csv.empty()) signal_list = split_list(signals_csv, false);

            std::vector<PfSignal> signals = read_decision_files(
                folder, filter ? &*filter : nullptr,
                signal_list ? &*signal_list : nullptr);
            if (signals.empty()) {
                std::printf("No signals found in %s\n", folder.c_str());
                return 0;
            }
            std::set<std::string> unique;
            for (const PfSignal& sgn : signals) unique.insert(sgn.ticker);
            std::printf("loaded %zu signal(s) for %zu ticker(s)\n",
                        signals.size(), unique.size());
            if (vote_events) {
                const std::size_t raw = signals.size();
                signals = events_only(signals);
                std::printf("fresh events only: %zu of %zu signal rows kept\n",
                            signals.size(), raw);
            }

            const std::vector<std::string> ticker_vec(unique.begin(), unique.end());
            const auto prices = load_close_prices(ticker_vec, crypto, ch_host,
                                                  !no_spike_guard);
            std::printf("loaded close prices for %zu date(s)\n", prices.size());

            PortfolioOptions opts;
            opts.initial_cash = initial_cash;
            opts.portfolio_size = portfolio_size;
            opts.priority_strategy = priority_strategy;
            opts.stop_loss_pct = stop_loss;
            opts.stale_exit_days = stale_exit_days;
            opts.commission = commission;
            opts.start_date = start_date;
            opts.rebalance = rebalance;
            opts.rebalance_threshold = rebalance_threshold;
            opts.lookback_days = lookback_days;
            opts.min_buy_signals = min_buy_signals;
            opts.vote_threshold = vote_threshold;
            opts.vote_exit_threshold = vote_exit_threshold;
            opts.vote_net = vote_net;
            opts.verbose = verbose;
            if (vote_threshold > 0)
                std::printf("vote mode: entries need >= %d, exits need >= %d "
                            "of the listed strategies%s\n",
                            vote_threshold,
                            vote_exit_threshold > 0 ? vote_exit_threshold
                                                    : vote_threshold,
                            vote_net ? " (net of sell votes)" : "");
            if (stale_exit_days > 0)
                std::printf("stale-price exit: close a position after %d "
                            "unchanged closes or %d days without a price\n",
                            stale_exit_days, stale_exit_days);
            PortfolioAccounting pf = run_portfolio_backtest(opts, signals, prices);
            const PfPerformanceSummary summary = pf.calculate_performance_summary();
            if (oneline) {
                std::string signals_cleaned =
                    signals_csv.empty() ? "ALL" : signals_csv;
                std::string joined;
                for (const char c : signals_cleaned)
                    joined += (c == ',') ? " | " : std::string(1, c);
                signals_cleaned = joined;
                std::printf(
                    "%s,%s,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%g,%zu,%zu,%.1f,%.2f,"
                    "%.2f,%.3f,%.2f,%.3f,%.1f,%d,%g,%d,%s,%s,%s,%s\n",
                    ch_universe.c_str(), sector.empty() ? "ALL" : sector.c_str(),
                    summary.cagr, summary.total_return_pct, summary.initial_value,
                    summary.final_value, summary.total_realized_pnl,
                    summary.total_unrealized_pnl, summary.total_commissions,
                    summary.total_trades, summary.winning_trades,
                    summary.win_rate_pct, summary.avg_win_pct, summary.avg_loss_pct,
                    summary.profit_factor, summary.max_drawdown_pct,
                    summary.sharpe_ratio, summary.avg_holding_days, portfolio_size,
                    stop_loss, lookback_days,
                    signal_folder.empty() ? signal_date.c_str()
                                          : signal_folder.c_str(),
                    start_date.c_str(), priority_strategy.c_str(),
                    signals_cleaned.c_str());
            } else {
                print_pf_performance_summary(summary);
            }
            if (accounting_reports) {
                pf.save_all_reports(prefix);
                std::printf(
                    "\nAccounting reports saved in %s/:\n"
                    "  transactions.csv, positions.csv, realized_pnl.csv,\n"
                    "  daily_snapshots.csv, cash_flows.csv, holdings.csv, "
                    "performance_summary.json\n",
                    prefix.c_str());
            }
        } catch (const std::exception& e) {
            std::fprintf(stderr, "portfolio backtest failed: %s\n", e.what());
            return 1;
        }
        return 0;
    }

    if (write_demo) {
        write_demo_csv("demo_prices.csv");
        return 0;
    }
    if (!ch_universe.empty()) {
        std::printf("mode: %s\n", production ? "production" : "testing");
        // Resolve the strategy selection before loading: an unknown
        // --only name exits here, not after a multi-minute load.
        const std::vector<Strategy> selected =
            select_strategies(production, only_csv);
        std::printf("strategies: %zu of %zu selected%s\n", selected.size(),
                    STRATEGIES.size(),
                    production ? " (production: good set only)"
                               : only_csv.empty() ? " (all)"
                                                  : " (only list)");
        // --gate: resolve the gate strategy before loading (an unknown
        // name exits here, like --only) and prepare the run set with
        // "+g_<gate>" name suffixes. gated_names is reserve()d before
        // any c_str() is taken and outlives the run, so the renamed
        // Strategy entries stay valid for every consumer of the results
        // (summary, decision files, score rows).
        const Strategy* gate = nullptr;
        std::vector<Strategy> run_set = selected;
        std::vector<std::string> gated_names;
        if (!gate_name.empty()) {
            if (production) {
                std::fprintf(stderr, "error: --gate is testing-only "
                                     "(not with --production)\n");
                return 1;
            }
            for (const Strategy& s : STRATEGIES)
                if (gate_name == s.name) { gate = &s; break; }
            if (!gate) {
                std::fprintf(stderr, "error: unknown strategy in --gate: %s\n",
                             gate_name.c_str());
                return 1;
            }
            gated_names.reserve(run_set.size());
            for (Strategy& s : run_set) {
                gated_names.push_back(std::string(s.name) + "+g_" + gate_name);
                s.name = gated_names.back().c_str();
            }
            std::printf("gate: buys require %s\n", gate_name.c_str());
        }
        std::vector<Frame> frames;
        try {
            frames = load_frames_from_clickhouse(ch_universe, ch_host, production,
                                                 !no_data_quality);
            std::printf("loaded %zu ticker frame(s) from ClickHouse\n\n", frames.size());
        } catch (const std::exception& e) {
            std::fprintf(stderr, "ClickHouse error: %s\n", e.what());
            return 1;
        }

        // Backtest every frame in parallel; reporting, summary and scoring
        // all consume these precomputed results (previously each stage
        // re-ran the strategies, so they ran three times per ticker).
        unsigned workers = threads == 0 ? std::thread::hardware_concurrency() : threads;
        if (workers == 0) workers = 1;
        const auto t0 = std::chrono::steady_clock::now();
        const std::vector<FrameResults> all_results = run_all_frames(frames, run_set, threads, gate);
        const double secs =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::printf("backtested %zu ticker(s) x %zu strategy(ies) on %u thread(s) in %.2f s\n\n",
                    frames.size(), selected.size(), workers, secs);
        for (std::size_t i = 0; i < frames.size(); ++i) print_results(frames[i], all_results[i], verbose);

        // Decision files for the portfolio backtest: --decisions-dir
        // names the folder; --write-decisions uses the default
        // output/testing_<universe>_<today> (output_crypto for
        // Crypto), the folder --signal-date looks for in portfolio
        // mode, so different universes' runs survive side by side.
        std::string eff_decisions_dir = decisions_dir;
        if (eff_decisions_dir.empty() && write_decisions) {
            eff_decisions_dir =
                std::string(ch_universe == "Crypto" ? "output_crypto" : "output") +
                "/testing_" + ch_universe + "_" + today_stamp();
        }
        if (!eff_decisions_dir.empty()) {
            write_decision_files(eff_decisions_dir, frames, all_results);
            std::printf("decision files written to %s\n\n", eff_decisions_dir.c_str());
        }

        const std::string default_testing = ch_universe == "Crypto"
            ? "final/crypto_testing.csv" : "final/stocks_testing.csv";

        // Summary stage: average this run's metrics into a testing file.
        // Runs by default; a write failure warns and continues (scoring
        // then falls back to whatever testing file already exists).
        if (write_testing) {
            const std::string out_path = !testing_out.empty() ? testing_out : default_testing;
            try {
                const std::vector<TestingRow> summary =
                    summarize_performance(frames, all_results, min_tstat,
                                          /*keep_all=*/!only_csv.empty());
                write_testing_csv(out_path, summary);
                print_testing_summary(summary, min_tstat);
                // The run's "best" set (top verdict-good base strategies
                // by t-stat) as a one-name-per-line file next to the
                // testing CSV, ready for a production run restricted to
                // it: --production --only @<this file>. Note --only
                // intersects with the production-flagged set.
                {
                    const std::filesystem::path best_path =
                        std::filesystem::path(out_path).parent_path() /
                        ("best_" + ch_universe + ".txt");
                    std::ofstream bf(best_path);
                    if (bf) {
                        std::size_t nb = 0;
                        for (const TestingRow& r : summary) {
                            if (r.tier == "best") {
                                bf << r.strategy << '\n';
                                ++nb;
                            }
                        }
                        std::printf("wrote %zu best-tier strategie(s) to %s\n",
                                    nb, best_path.string().c_str());
                    }
                }
                // Scoring below should use the file just written, unless
                // the user named a different input file.
                if (testing_file.empty()) testing_file = out_path;
            } catch (const std::exception& e) {
                std::fprintf(stderr, "writing testing file failed: %s (continuing)\n", e.what());
            }
        }

        // Scoring: aggregate the run's decisions into `strategy` rows.
        const std::string testing_path = !testing_file.empty() ? testing_file : default_testing;
        try {
            const TestingMetrics testing = load_testing_metrics(testing_path);
            std::vector<ScoreRow> rows = build_score_rows(frames, all_results, testing);
            std::printf("score rows: %zu (testing metrics from %s)\n",
                        rows.size(), testing_path.c_str());
            // A production run inserts only the most recent date's rows:
            // the stored history is already in the table from earlier
            // runs, and re-writing the whole ~250-day window every night
            // is pure merge churn. --insert-all-dates restores the full
            // window (catch-up after missed days, or a deliberate
            // refresh of history on revised prices).
            if (production && !insert_all_dates && !rows.empty()) {
                std::string latest = rows.front().date;
                for (const ScoreRow& r : rows)
                    if (r.date > latest) latest = r.date;
                const std::size_t total = rows.size();
                rows.erase(std::remove_if(rows.begin(), rows.end(),
                                          [&latest](const ScoreRow& r) {
                                              return r.date != latest;
                                          }),
                           rows.end());
                std::printf("production insert: latest date only (%s) — %zu of %zu "
                            "score row(s); --insert-all-dates writes the full window\n",
                            latest.c_str(), rows.size(), total);
            }
            if (inserting) {
                insert_scores(rows);
            } else if (production) {
                std::printf("dry run (--no-insert) — score rows computed, not written\n");
            } else {
                std::printf("testing run — score rows computed only; "
                            "inserts happen on production runs\n");
            }
        } catch (const std::exception& e) {
            if (inserting) {
                std::fprintf(stderr, "scoring failed: %s\n", e.what());
                return 1;
            }
            std::printf("scoring skipped: %s\n", e.what());
        }
        return 0;
    }
    std::printf("no universe given — running the synthetic demo series\n\n");
    run_frame(make_demo_frame(), STRATEGIES);
    return 0;
}
