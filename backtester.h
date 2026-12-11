// ============================================================================
//  backtester.h — shared types and engine declarations.
//
//  A C++ port of the Rust backtester (github.com/rogerjbos/backtester),
//  split into modules that mirror the Rust layout:
//
//    Rust                          C++
//    ---------------------------   ------------------------------------------
//    lib.rs (types + engine)       backtester.h / backtester.cpp
//    signals/*.rs                  strategies/*.cpp (one file per module:
//                                  trend_following, technical, bots, mfpr)
//    strategy_config.rs            strategies/registry.cpp (STRATEGIES)
//    src/clickhouse.rs (read)      clickhouse_load.h / clickhouse_load.cpp
//    main.rs                       main.cpp
//
//  Build with CMake (see CMakeLists.txt): a single `backtester` binary,
//  linked against the official clickhouse-cpp client library.
//    cmake -B build -S . && cmake --build build -j
//    ./build/backtester                              synthetic demo
//    PG=<password> ./build/backtester --ch-universe LC1 [--host ace|mini]
//    ./build/backtester --write-demo                 demo series as CSV
//  The ClickHouse password comes from the PG environment variable, exactly
//  as in the Rust code.
//
//  CORRECTNESS NOTES — Roger opted for correctness over exact
//  comparability with the Rust engine (2026-11-15), so where the Rust
//  behaviour is a bug, this port does NOT mirror it:
//    - max_drawdown is measured on the cumulative P&L curve (Rust used
//      the raw per-bar result array). Calmar = (mean x 252)/max_drawdown;
//      the recovery factor uses NET profit (Rust used gross).
//    - profit_per_trade is NET profit per trade (Rust divided GROSS
//      profit by the trade count).
//    - profit_factor is the 999 cap for a strategy with profits and no
//      losses (Rust reported 0.0 — which also sorted it last in the
//      summary and zeroed its score contribution).
//    - win_loss_ratio is winning trades / losing trades by count,
//      matching its name (Rust computed avg_gain / avg_loss, identical
//      to realized_risk_reward). No losing trades -> the 999 cap.
//    - The summary stage uses approach 2 only (2026-11-17). The Rust
//      summary pooled approach 1 and approach 2 as two samples per
//      ticker. Since 2026-11-18 approach 1 is not computed at all
//      (Roger's direction: no calculations nothing uses); the
//      per-ticker tables show approach 2 and its long-only variant.
//    - sma() emits its first value at the first full window
//      (index lookback - 1); the Rust loop starts one bar later.
//  Additions with no Rust counterpart (printed output and summary
//  means only — the testing CSV and the strategy table keep the exact
//  Rust formats):
//    - median_trade, expectancy_tstat and max_consecutive_losses in
//      Metrics, and breadth (the % of summary samples whose expectancy
//      is positive) in the summary stage.
//  Still mirrored, as conventions of the system rather than bugs:
//    - Results are per-bar P&L in PRICE POINTS, not returns.
//    - Sharpe/Sortino are computed over the whole per-bar result array,
//      zeros included (sample std-dev, x sqrt(252)).
//    - The engine reads opens with null -> 0.0 (Rust: .unwrap_or(0.0));
//      in practice the price query excludes any ticker with a null
//      adjusted column, so this does not arise on real data.
//    - Strategies see missing bars as NaN and skip them.
// ============================================================================
#pragma once

#include <cstddef>
#include <map>
#include <string>
#include <utility>
#include <vector>

// The NaN used for missing values (Rust/polars nulls become this in a
// Frame). Defined once in backtester.cpp; extern so every module shares it.
extern const double NAN_D;

// Frame — the mini-DataFrame. Rust strategies receive a polars DataFrame
// and pull columns by name; here the columns are public member vectors.
// All columns in a Frame have the same length; size() is the row count
// (Rust: df.height()).
struct Frame {
    std::string ticker;
    std::string universe;
    std::vector<std::string> date;
    std::vector<double> open, high, low, close, volume;

    std::size_t size() const { return close.size(); }
};

// Data-quality screen for loaded price data (added 2026-11-16; the Rust
// backtester has no equivalent). Returns "" when the frame is clean,
// else the first failing reason: "structural", "spike", "scale" or
// "range".
// The ClickHouse loader drops a failing ticker outright — one bad print
// poisons every signal that touches it, so bars are never repaired.
//   structural — a bar is impossible: a missing (NaN) or non-positive
//     price, high below the open/close, or low above them.
//   spike — an isolated bad tick: one bar's open or close is more than
//     5x (or under 0.2x) BOTH neighbouring bars and reverts the next
//     bar. A big move that persists is not a spike.
//   scale — penny-name absurdity: the median close is under $0.10 while
//     the maximum close is over 100x the median. Only applied when
//     apply_scale is true (equity loads; skipped for Crypto, where
//     sub-$0.10 bases with 100x runs are legitimate).
//   range — split-compounded adjusted prices: the maximum close is over
//     100x the median of the last 252 bars. Tiingo multiplies early
//     adjusted closes by the cumulative split factor, so a repeat
//     reverse-splitter's history sits orders of magnitude above its
//     current level (DCTH's max adjusted close is 5.1e11 against a
//     recent median of $11.46) — internally consistent bars that swamp
//     every price-point statistic. Also equity-only (apply_scale).
std::string data_quality_reason(const Frame& f, bool apply_scale);

// Removes isolated one-day price prints from a (date, close) series
// sorted by date: an interior point is dropped when it deviates from
// BOTH neighbours by more than `factor` in the same direction (above
// factor x both, or below both / factor). Judged against the original
// neighbours; endpoints are never dropped; a move that persists into
// the next bar (a genuine step) is kept — as is a two-day spike, the
// known limit of any both-neighbours test. Returns the number of
// points dropped. Used by the portfolio price load at factor 2:
// Tiingo's adjusted closes contain one-day prints ~4-5x off that the
// per-ticker frame screen (5x spike bar, whole-ticker verdicts) does
// not catch, and the portfolio sim was booking them as real trades.
std::size_t drop_isolated_spikes(
    std::vector<std::pair<std::string, double>>& series, double factor);

// Rebases adjustment-factor flips in an adjusted-close series, in
// place. equity.usd holds two ingestion vintages per (symbol, date)
// with different cumulative adjustment factors, and FINAL's surviving
// row can switch vintage mid-series: adjClose then steps by ~3-5x
// overnight and STAYS there, while the raw close is smooth — a fake
// return no both-neighbours spike test can see. Walk the ratio
// adjClose/close; when it jumps by more than `band` (either way) on a
// day with splitFactor == 1 and divCash == 0 — so neither a real
// split nor a special dividend explains it — divide every subsequent
// adjusted close by the jump, restoring one consistent vintage.
// Returns within each segment and across the flip day (which falls
// back to the raw-close move) are then economically right. Returns
// the number of flips rebased. The four vectors are parallel, in
// date order.
std::size_t rebase_factor_flips(std::vector<double>& adj,
                                const std::vector<double>& close,
                                const std::vector<double>& split_factor,
                                const std::vector<double>& div_cash,
                                double band);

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
    // Production membership (2026-11-16): true for the verdict-good set
    // whose implementations live in strategies/proprietary.cpp. A
    // production run executes only flagged entries; testing runs take
    // the whole registry (or an --only subset). See select_strategies
    // in strategies/registry.h.
    bool production = false;
};

// Metrics — the Rust Backtest struct's numeric fields (lib.rs
// compute_metrics). avg_loss is stored positive; max_loss is negative.
struct Metrics {
    double expectancy = 0.0, profit_factor = 0.0, hit_ratio = 0.0;
    double realized_risk_reward = 0.0, avg_gain = 0.0, avg_loss = 0.0;
    double max_gain = 0.0, max_loss = 0.0;
    double sharpe_ratio = 0.0, sortino_ratio = 0.0;
    double max_drawdown = 0.0, calmar_ratio = 0.0;
    double win_loss_ratio = 0.0, recovery_factor = 0.0, profit_per_trade = 0.0;
    int buys = 0, sells = 0, trades = 0;
    // Additions vs Rust (see the header notes): the median closed-trade
    // result, the expectancy t-stat, and the longest run of consecutive
    // losing trades, all over the closed trades in exit order.
    double median_trade = 0.0, expectancy_tstat = 0.0;
    int max_consecutive_losses = 0;
};

struct Decision {
    std::string date;
    const char* action;  // "buy" / "sell"
};

struct Performance {
    Metrics approach2;  // "_se": only the opposing signal closes
    // Approach 2 over the long trades only (2026-11-18): a sell closes
    // a long and never opens a short. The summary reports it as a
    // second row, "<name>_lo", next to the long/short row.
    Metrics approach2_lo;
    std::vector<Decision> decisions;
};

// ---------------------------------------------------------------------------
//  EngineConfig — intraday v1 (2026-12-07). Global engine settings set by
//  main.cpp from the --freq / --eod-flat / --slippage-bp flags. The
//  defaults reproduce the daily engine exactly, so any run that does not
//  pass the new flags is byte-identical to the pre-intraday build:
//    bars_per_year — annualisation factor in compute_metrics (Sharpe /
//      Sortino use sqrt(bars_per_year), Calmar mean * bars_per_year).
//      252 daily; 252 * 78 = 19656 for 5-minute bars; 252 * 7 = 1764
//      for clock-hour bars (7 per session).
//    eod_flat — when true, backtest_performance force-closes any open
//      long/short at the CLOSE of each trading day's last bar, so no
//      position is held overnight. (The one place the engine prices at
//      a close rather than an open — a forced 16:00 exit is a close.)
//    slippage_bp — per-side slippage in basis points of the trade price,
//      deducted from every closed trade's P&L in backtest_performance:
//      cost = slippage_bp / 10000 * (entry_price + exit_price). The
//      universe engine has no commission concept (price-point P&L), so
//      slippage lives here rather than in the portfolio --commission.
// ---------------------------------------------------------------------------
struct EngineConfig {
    double bars_per_year = 252.0;
    bool eod_flat = false;
    double slippage_bp = 0.0;
};
extern EngineConfig ENGINE;

// The engine (backtester.cpp).
Metrics compute_metrics(const std::vector<double>& total_result, int buys, int sells);
Performance backtest_performance(const Frame& df, const BuySell& side);

// The result of running every strategy over one frame: (strategy, its
// performance) pairs, in registry order. Computed ONCE per frame — in
// parallel across frames — and shared by reporting, the summary stage,
// and scoring, so the three can never see different numbers.
using FrameResults = std::vector<std::pair<const Strategy*, Performance>>;

// Runs every strategy over every frame on a pool of worker threads
// (threads = 0 picks the hardware core count). Frames are independent
// and the strategies are pure functions, so this is embarrassingly
// parallel; results come back indexed by frame, in input order, and are
// identical to a sequential run. This is the counterpart of the Rust
// run_all_backtests() fanning out over tokio — except it fans out over
// tickers rather than over strategies within one ticker, which balances
// better when there are hundreds of tickers and few strategies.
std::vector<FrameResults> run_all_frames(const std::vector<Frame>& frames,
                                         const std::vector<Strategy>& strategies,
                                         unsigned threads,
                                         const Strategy* gate = nullptr);

// Reporting (backtester.cpp).
void print_metrics(const char* label, const Metrics& m);
// Prints one frame's per-strategy tables. The decisions lists (every
// signal date, per strategy) print only when verbose is true — on a
// universe run they bury the tables, so main passes its --verbose flag
// (default off); run_frame passes true so the demo keeps them.
void print_results(const Frame& f, const FrameResults& results, bool verbose = false);
void run_frame(const Frame& f, const std::vector<Strategy>& strategies);

// ---------------------------------------------------------------------------
//  Scoring — the C++ counterpart of the Rust score() + insert path.
//
//  The Rust `strategy` table does NOT hold per-strategy backtest results.
//  score() aggregates SIGNALS: one row per (date, universe, ticker), where
//  `side` is the net signal count across strategies that day (+1 per buy,
//  -1 per sell), and each metric is the SUM of the firing strategies'
//  historical testing metrics (from final/{stocks,crypto}_testing.csv),
//  negated for sells — except profit_factor, which is summed unsigned.
//  Metrics are rounded to 2 decimals. insert_score_dataframe() then writes
//  the rows to BOTH ClickHouse servers.
// ---------------------------------------------------------------------------
struct StrategyMetrics {
    double risk_reward = 0.0, sharpe_ratio = 0.0, sortino_ratio = 0.0;
    double max_drawdown = 0.0, calmar_ratio = 0.0, win_loss_ratio = 0.0;
    double recovery_factor = 0.0, profit_per_trade = 0.0, expectancy = 0.0;
    double profit_factor = 0.0;
};

// Keyed by (strategy name, universe), as in the Rust testing files.
using TestingMetrics = std::map<std::pair<std::string, std::string>, StrategyMetrics>;

struct ScoreRow {
    std::string date;  // "YYYY-MM-DD" — a signal date
    std::string universe;
    std::string ticker;
    long long side = 0;
    long long buys = 0, sells = 0;  // raw decision counts behind side (side == buys - sells)
    StrategyMetrics metrics;
};

// Reads a final/{tag}_testing.csv (strategy, universe, ..., risk_reward,
// sharpe_ratio, ...). Throws std::runtime_error if the file cannot be read.
TestingMetrics load_testing_metrics(const std::string& path);

// ---------------------------------------------------------------------------
//  Summary stage — based on the Rust summary_performance(), with one
//  major deliberate change. In Rust, save_backtest() writes per-ticker
//  rows for BOTH accounting approaches and the summary averages them.
//  Since 2026-11-17 this port uses ONLY approach 2 (the "_se" rule:
//  only the opposing signal closes a position), grouped by (strategy,
//  universe): every metric is a MEAN across tickers, N is the ticker
//  count (one approach-2 sample per ticker), strategies averaging
//  <= 3 trades are dropped, and rows are sorted verdict-good first,
//  then profit_factor descending (the Rust sort is profit_factor
//  alone). Approach 1 is not computed at all (removed 2026-11-18,
//  at Roger's direction). Since 2026-11-18 every strategy also gets
//  a second row, "<name>_lo": the same approach-2 accounting over
//  the long trades only (a sell closes a long; it never opens a
//  short), so a signal's long/short and long-only quality can be
//  compared side by side. The _lo rows exist only in the summary
//  and the testing CSV; scoring looks metrics up by real strategy
//  name, so they never contribute to score rows. Another deliberate
//  deviation: the Rust
//  version normalizes universe labels (LC1/LC2 -> LC), but the
//  committed final/ files and score()'s join both use the raw label
//  (LC1), so this port groups by the frame's universe as-is.
// ---------------------------------------------------------------------------
struct TestingRow {
    std::string strategy;
    std::string universe;
    double hit_ratio = 0.0, risk_reward = 0.0, avg_gain = 0.0, avg_loss = 0.0;
    double max_gain = 0.0, max_loss = 0.0;
    double buys = 0.0, sells = 0.0, trades = 0.0;  // means, hence fractional
    long long n = 0;                               // tickers averaged
    double sharpe_ratio = 0.0, sortino_ratio = 0.0, max_drawdown = 0.0;
    double calmar_ratio = 0.0, win_loss_ratio = 0.0, recovery_factor = 0.0;
    double profit_per_trade = 0.0, expectancy = 0.0, profit_factor = 0.0;
    // Additions vs Rust: means of the per-ticker median trade, expectancy
    // t-stat and max consecutive losses, plus breadth — the % of
    // tickers whose expectancy, on the row's basis, is positive. Carried in
    // memory and printed by print_testing_summary; NOT written to the
    // testing CSV, whose format is shared with Rust.
    double median_trade = 0.0, expectancy_tstat = 0.0, max_consecutive_losses = 0.0;
    double breadth = 0.0;
    // Verdict tier, assigned by summarize_performance: "best" for the
    // top BEST_TIER_N verdict-good BASE strategies by mean expectancy
    // t-stat, "good" for the other verdict-good rows, "bad" otherwise.
    // _lo rows are never "best" — they are derived views of a strategy,
    // not strategies, and their mean t-stats degenerate at small trade
    // counts. Empty until the summary assigns it. Not written to the CSV.
    std::string tier;
};

// How many verdict-good base strategies earn the "best" tier.
inline constexpr std::size_t BEST_TIER_N = 5;

// Averages the per-frame results into summary rows (see the section
// comment above) and sorts them: verdict-good rows first (at the
// min_tstat bar), then profit factor descending within each group.
// Rows are filtered to mean trades > 3 (the Rust behavior) unless
// keep_all is set — main.cpp sets it for --only runs, where the user
// named the strategies explicitly and expects every one in the output.
std::vector<TestingRow> summarize_performance(const std::vector<Frame>& frames,
                                              const std::vector<FrameResults>& all_results,
                                              double min_tstat = 2.0,
                                              bool keep_all = false);

// Writes rows in the exact final/{tag}_testing.csv format, creating the
// parent directory if needed. Throws std::runtime_error on failure.
void write_testing_csv(const std::string& path, const std::vector<TestingRow>& rows);

// Prints the summary rows as a compact table, including the addition
// metrics and breadth that the CSV format has no columns for. The last
// column is a verdict: "good" when the strategy's mean expectancy is
// positive AND its mean expectancy t-stat is at least min_tstat
// (default 2.0, settable with --min-tstat), otherwise "bad". A count of
// good strategies is printed under the table. At most max_rows rows
// print (default 100, --top N; 0 = all) — rows arrive sorted
// best -> good -> bad, and every best/good row prints even past the
// cap, so only bad rows are ever omitted. Print-only: the testing
// CSV always carries every row.
void print_testing_summary(const std::vector<TestingRow>& rows, double min_tstat = 2.0,
                           std::size_t max_rows = 100);

// Aggregates the decisions in the precomputed per-frame results into
// score rows, mirroring score(). A strategy with no testing row for the
// universe still contributes its side; its metrics contribute 0 (the Rust
// left join + sum behaves the same way).
std::vector<ScoreRow> build_score_rows(const std::vector<Frame>& frames,
                                       const std::vector<FrameResults>& all_results,
                                       const TestingMetrics& testing);

// Synthetic demo data (backtester.cpp): a deterministic three-regime
// staircase series the structure logic can read. --write-demo exports it
// as CSV so the identical series can be fed to the Rust backtester for a
// parity check.
Frame make_demo_frame();
void write_demo_csv(const std::string& path);
