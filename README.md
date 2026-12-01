# backtester (C++ port)

A C++ port of the Rust backtester (github.com/rogerjbos/backtester), built to
mirror its behavior: load a universe of tickers from ClickHouse, run every
registered strategy over every ticker, summarize the results into a testing
metrics file, aggregate today's signals into score rows weighted by those
metrics, and — on production runs — insert the scores into the `strategy`
table on both home servers.

Where the Rust code was found to be wrong, the port fixes it rather than
mirroring it (see **Correctness notes** below), so C++ numbers will diverge
from Rust numbers where Rust was wrong.

## Build

Requires CMake and a C++20 compiler. Dependencies (clickhouse-cpp v2.6.2,
tabulate v2.2) are fetched automatically by CMake FetchContent on the first
configure.

```sh
cmake -B build -S .
cmake --build build -j
```

After changing `CMakeLists.txt`, re-run the configure step before building.
Source-only changes need just the build step.

## Running

With no arguments the program runs a synthetic demo series (no database
needed):

```sh
./build/backtester
```

ClickHouse runs need the database password in the `PG` environment variable
(the same variable the Rust code uses):

```sh
export PG=...        # never hard-code it or commit it
```

```sh
# Testing run: backtest LC1, write final/stocks_testing.csv, print scores.
# Testing runs never write to the database.
./build/backtester --ch-universe LC1

# Production run: production price queries, and scores are INSERTED into
# the strategy table on Ace and Mini by default.
./build/backtester --ch-universe LC1 --production

# Production dry run: everything except the insert.
./build/backtester --ch-universe LC1 --production --no-insert
```

### Data quality

Loaded tickers are screened before backtesting (2026-11-16; the Rust
backtester has no equivalent). A ticker is dropped outright — bars are
never repaired — when `data_quality_reason()` finds:

- **structural**: a missing or non-positive price, or a bar whose high
  is below its open/close or whose low is above them;
- **spike**: an isolated bad tick — one bar's open or close more than
  5x (or under 0.2x) *both* neighbouring bars, reverting the next bar.
  A big move that persists is not a spike;
- **scale**: the median close is under $0.10 while the maximum close is
  over 100x the median — a penny name with an absurd adjusted range.
  Equities only; skipped for Crypto, where sub-$0.10 bases with 100x
  runs are real;
- **range**: the maximum close is over 100x the median of the last 252
  bars. Tiingo multiplies early adjusted closes by the cumulative
  split factor, so repeat reverse-splitters carry histories orders of
  magnitude above their current level (DCTH's max adjusted close is
  5.1e11 against a recent median of $11.46). The bars are internally
  consistent — no spike, nothing structural — but in price points they
  swamp every statistic the ticker touches; this is the pattern behind
  the SC run's million-point expectancies and degenerate t-stats. On
  SC it drops ~41 of ~1,900 tickers. Equities only.

The loader prints the drop counts by reason and the first ten names.
`--no-data-quality` skips the screen, e.g. to A/B a universe against
an earlier unfiltered run. Note the screen changes what a run sees:
summary N, score rows and production inserts are computed from the
tickers that pass. The range check compares levels within the loaded
frame, so production's one-year window is naturally unaffected — the
compounded history only exists in testing's full price history.

### Combined universes

`--ch-universe` also takes the combined names from the Rust config
(`UniverseConfig::DEFINITIONS`). A combined run loads every sub-batch's
tickers and labels all summary and score rows with the combined name:

| Name | Sub-batches |
|---|---|
| `LC` | LC1, LC2 |
| `SC` | SC1, SC2, SC3, SC4 |
| `MC` | MC1, MC2 |
| `Micro` | Micro1, Micro2, Micro3, Micro4, Micro5, Micro6 |
| `Stocks` | all fourteen batches above |
| `Crypto` | (crypto table, no batches) |

```sh
# The real production LC run: LC1 + LC2, rows labelled LC.
./build/backtester --ch-universe LC --production
```

Note: Ace's `univ` table also contains `Micro5` and `Micro6` batches
(1,072 and 1,105 tickers), which the Rust definitions do not include in
`Micro` or `Stocks`. They are left out here to match the Rust config;
adding them is a one-line change in `expand_universe` in
`clickhouse_load.cpp`.

### Modes

The mode flag decides both the price queries and whether scores are written,
exactly as in the Rust backtester:

| | Testing (default) | Production (`--production`) |
|---|---|---|
| Min. history, equities | 1000 days | 250 days + recency filter |
| Min. history, crypto | 360 days | 120 days + recency filter |
| Testing file written | yes (unless `--no-write-testing`) | yes |
| Scores inserted | never | yes, unless `--no-insert` |
| Strategies run | all 151 (or an `--only` subset) | the flagged good set only (41) |

`--insert-scores` is still accepted for compatibility with older command
lines but changes nothing — the mode decides.

Production runs execute only the registry entries flagged `production`
in `strategies/registry.cpp` — the verdict-good set whose
implementations live in `strategies/proprietary.cpp`. Testing runs
execute the whole registry unless `--only` narrows them to a named
subset (the handful being refactored, say). `--only` applies after the
production filter, so it can narrow a production run but never add a
non-good signal to one; names are validated before any data loads.

### Flags

| Flag | Meaning |
|---|---|
| `--ch-universe <name>` | Load and backtest this universe (a batch like `LC1`, a combined name like `LC` or `Stocks`, or `Crypto`) |
| `--host ace\|mini\|<ip>` | Server to read prices from (default `ace`) |
| `--production` | Production mode (see table above) |
| `--no-insert` | Production dry run: compute scores, don't write them |
| `--only <a,b,...>` / `--only @<file>` | Run only the named strategies (comma-separated, or one per line in a file). Validated against the registry before loading; intersects with the production set on production runs |
| `--threads N` | Worker threads for the backtests (0 = all cores) |
| `--min-tstat X` | T-stat bar for the summary table's verdict column (default 2.0) |
| `--verbose` | Also print each strategy's decisions list (every signal date) in the per-ticker output; off by default, the demo always shows them |
| `--write-testing` / `--no-write-testing` | Write `final/<tag>_testing.csv` after the run (default: write) |
| `--testing-out <path>` | Testing file output path (implies `--write-testing`) |
| `--testing-file <path>` | Testing metrics file to score against (default `final/stocks_testing.csv`, or `final/crypto_testing.csv` for Crypto) |
| `--write-demo` | Regenerate `demo_prices.csv` |
| `--decisions-dir <dir>` | After a ClickHouse run, write decision files (`{ticker}_{strategy}_decisions.csv`) into `<dir>` — the input layout of the portfolio backtest below |
| `--write-decisions` | After a ClickHouse run, write decision files into the default folder `output/testing_<universe>_<yyyymmdd>` (`output_crypto` for Crypto; today's date), so different universes' runs survive side by side |
| `--portfolio` | Portfolio mode: trade a testing run's decision files as one portfolio (see below); the remaining portfolio flags apply only in this mode |
| `--signal-date <yyyymmdd>` / `--signal-folder <path>` | Decision folder: `output/testing_<universe>_<date>` (`output_crypto` for Crypto), or an explicit path |
| `--priority-strategy <name>` | Ranking counts this strategy's buy signals (required in portfolio mode unless `--vote` is given; in vote mode it only breaks ranking ties) |
| `--portfolio-size N` | Maximum simultaneous positions (default 20) |
| `--stop-loss X` | Stop-loss fraction below average cost (default 0.10; 0 disables) |
| `--stale-exit-days N` | Stale-price exit (default 5; 0 disables): close a position after N straight trading days with no change in its closing price, or after N trading days with no price data at all (a delisted name whose series has ended — it exits at its last known price). Runs with the stop-loss check, before sell signals |
| `--start-date <date>` | Ignore signals before this date |
| `--signals <a,b,...>` | Only these strategies' decision files (matched by the filename-derived name) |
| `--tickers <a,b,...>` | Only these tickers (intersected with the universe/sector filter) |
| `--sector <name>` | Sector filter via `equity.fundamentals_list` |
| `--commission X` | Flat commission per transaction (default 0.50) |
| `--lookback-days N` / `--min-buy-signals N` | Buy-signal window in calendar days, and the signal count a ticker needs within it to qualify (defaults 1 / 1) |
| `--vote N` | Ensemble voting over the `--signals` strategies: a ticker enters when at least N distinct strategies vote buy in the window (ranked by vote count) and a position exits when at least N vote sell on the same day. Replaces the priority-strategy gate; `--min-buy-signals` is ignored in this mode |
| `--vote-exit N` | Exit votes needed in vote mode, if different from the entry threshold (default: same as `--vote`). The entry veto follows this threshold too. `--vote 2 --vote-exit 1` = enter on agreement, exit on any sell |
| `--vote-events` | Count fresh signal events only: per (ticker, strategy), repeated buy rows while already long (state strategies print one per bar) collapse to the first, likewise sells. Applies to the loaded decisions before any mode runs |
| `--vote-net` | Vote mode variant: a ticker qualifies when distinct buy votes minus distinct sell votes over the window reach `--vote`, ranked by that net count (then buy votes); no entry veto — sells subtract instead of blocking. Needs `--vote` |
| `--no-spike-guard` | Portfolio price load only: keep the raw adjusted closes. By default the load (a) drops any close beyond 2x both of its neighbours (either direction) and (b) rebases adjustment-factor flips — days where adjClose/close jumps beyond 2x with splitFactor 1 and no dividend, the signature of equity.usd's two ingestion vintages switching mid-series (the raw close is smooth; the adjusted level steps ~3–5x and stays). Both species otherwise book as real trades |
| `--rebalance` / `--rebalance-threshold X` | Monthly sell-only trims back to equal weight when a position deviates by more than X (default 0.10) |
| `--initial-cash X` | Starting cash (default 10000, the Rust binary's hardcoded value) |
| `--accounting-reports` / `--prefix <name>` | Write the report files into a folder named `<prefix>` (default `portfolio`) |
| `--oneline` | Print the one-line CSV summary used for batch runs |

### Portfolio backtest

The Rust `portfolio_backtest` binary, as a mode of this program. It
trades the decision files of a testing run as a single portfolio:
at most `--portfolio-size` equal-weight positions, filled in
priority-strategy signal-count order, with a stop-loss, execution at
the **next calendar day's close**, optional monthly rebalancing
(sell-only trims), and full accounting. Prices are closes only
(`max(adjClose)` per date from `equity.usd`, `max(close)` for
crypto), loaded for the tickers that appear in the decision files.

```sh
# 1. A testing run that also writes its decision files (into
#    output/testing_LC_<today> by default; --decisions-dir overrides):
./build/backtester --ch-universe LC --write-decisions

# 2. Trade them as a 20-position portfolio ranked by star signals:
./build/backtester --portfolio --ch-universe LC \
    --signal-folder output/testing_LC_20261117 --priority-strategy star

# With accounting reports (transactions/positions/P&L/snapshots/JSON
# written into ./portfolio/):
./build/backtester --portfolio --ch-universe LC --signal-date 20261117 \
    --priority-strategy star --accounting-reports --verbose

# Ensemble voting: buy when at least 2 of the 3 listed strategies say
# buy, sell when at least 2 say sell (no priority strategy needed):
./build/backtester --portfolio --ch-universe LC \
    --signal-folder output/testing_LC_20261118 \
    --signals star,vol_adj_momentum,volatility_boundary_b150 --vote 2 \
    --start-date 2020-01-02 --accounting-reports
```

Vote mode (added 2026-11-18) generalizes the single-signal rules:
votes are **distinct strategies**, counted over the same lookback
window as buys; exits need their votes on a single day; and the entry
veto — a ticker with a sell signal in the window is skipped — follows
the exit threshold, so with a single threshold one strategy's sell
does not block a qualifying buy. Entry and exit thresholds can be
split with `--vote-exit`: `--vote 2 --vote-exit 1` keeps the
agreement filter on entries while restoring the responsive any-sell
exit (and veto). With one strategy listed and `--vote 1` the mode
reduces to the classic behaviour for that strategy (its own buys rank
it, its own sells close it). The classic any-sell exit is the special
case the overlay tests used: priority entries plus every listed
strategy's sells.

Two variants (2026-11-19) target the many-signal case — a production
run has ~41 strategies voting on every ticker. `--vote-events`
collapses each (ticker, strategy) series to fresh events first, so a
state strategy votes once when it flips instead of once per bar it
stays in state. `--vote-net` then scores a ticker as buy votes minus
sell votes over the window: entry needs the net to reach the
threshold, ranking follows the net, and there is no veto. Together
they suit a small book fed by many prolific signals, where the
problem is ranking candidates and not churning on exit noise rather
than finding candidates at all.

Semantics preserved from the Rust binary, including the quirks:

- Only dates that carry signals are visited: stop-losses,
  mark-to-market and snapshots happen on those dates alone.
- Buys and sell-signals execute at the next **calendar** day's price;
  if that day has no price (a weekend), the order silently dies.
- The candidate ranking counts **only** the priority strategy's buy
  signals. A ticker whose buy signals all come from other strategies
  is never ranked, however many fired — `--min-buy-signals` counts
  all strategies, the ranking does not.
- Position size is total portfolio value / portfolio size, whole
  shares, recomputed per candidate as slots fill.
- Commission is a flat amount per transaction, inside the cost basis.
- Remaining positions are liquidated at the last snapshot date's
  prices with zero commission; the performance summary's profit
  factor is computed from per-trade P&L **percentages**, not dollars,
  as in the Rust accounting module.
- One presentational fix: the Rust binary prints report filenames as
  `<prefix>_transactions.csv`, but its saver writes
  `<prefix>/transactions.csv` etc. The port writes the saver's files
  and prints the real paths.

## Pipeline

1. **Load** — tickers for the universe from the `univ` table (crypto from
   `equity.crypto`), prices from `equity.usd` / `equity.crypto`, streamed
   into in-memory frames over the ClickHouse native protocol (port 9000).
2. **Backtest** — every registered strategy over every ticker, in parallel
   across tickers. The engine computes approach 2 and its long-only
   variant; the per-ticker tables show both.
3. **Summarize** — approach-2 (`_se`) per-ticker results are averaged
   per (strategy, universe) into `final/<tag>_testing.csv` (strategies
   averaging ≤ 3 trades are dropped). Each strategy yields two rows:
   the plain name (long/short) and `<name>_lo` (approach 2 over the
   long trades only — a sell closes a long, never opens a short).
   Approach 1 is not computed at all (removed 2026-11-18). Universe labels are written
   as passed (a single batch stays LC1; a combined run is labelled
   LC), matching the Rust universe_label and the score join.
4. **Score** — each ticker's signal decisions are combined with the testing
   metrics into one score row per (date, universe, ticker).
5. **Insert** (production only) — score rows go into `equity.strategy` on
   both Ace (192.168.86.46) and Mini (192.168.86.56), in batches of 1000.
   After inserting, the program prints a verification line per server —
   the deduplicated row count and the stored min/max dates — so a bad
   insert can't pass silently.

## Layout

| File | Contents |
|---|---|
| `main.cpp` | Command-line handling and pipeline wiring |
| `backtester.h` / `.cpp` | Shared types, the backtest engine, metrics, reporting, summary and scoring |
| `portfolio.h` / `.cpp` | The portfolio backtest: accounting (positions, transactions, realized/unrealized P&L, snapshots, performance summary) and the simulation — a port of the Rust `portfolio_accounting.rs` + `portfolio_backtest.rs` |
| `clickhouse_load.h` / `.cpp` | The only file that includes ClickHouse headers: price loading and score insertion |
| `strategies/sample.h` / `.cpp` | Shared indicator helpers (sma, ema, smoothed_ma, rsi, macd) |
| `strategies/trend_following.*` | `sma200_structure`, `fibonacci_range`, `heikin_ashi`, `donchian_indicator_inverse`, the `tf1`–`tf14` family (those not in `proprietary.*`), `rsi_level_15`…`rsi_level_35`, and the rest of `trend_following.rs` |
| `strategies/bots.*` | All of `bots.rs` not in `proprietary.*`: the Bollinger / countdown / DeMarker / Fisher / RSI / stochastic contrarian families (extremes, duration, divergences), and the `pattern_*` set including TD Waldo 2, 5, 5_rev, 6, 8 |
| `strategies/technical.*` | The `tech::` helper library: all active indicator functions from the Rust `technical.rs` (sma, ema, smoothed_ma, volatility, VAMA, macd, atr, atr_ema, rsi, stochastic, Bollinger/Keltner bands, ADX, Ichimoku, supertrend, and more), plus `parabolic_sar`, which has no Rust counterpart and follows Wilder's construction |
| `strategies/mfpr.*` | All of `mfpr.rs` not in `proprietary.*`: `hikkake`, `tower`, `quintuplets_*`, the remaining `heikin_ashi_*` and `candlestick_*` variants, the `contrarian_*` indicator-gated patterns, and the rest, plus the `get_body` / `get_wick` price-scale thresholds |
| `strategies/demark.*` | Tom DeMark strategies with no Rust-file counterpart (ported 2026-11-16 from standalone pastes): `td_absolute_retracement`, `td_sequential`, `td_combo` (the TD moving averages are in `proprietary.*`; `td_lines` is here — its SC-only verdict rested on artifact-scale numbers) |
| `strategies/other.*` | Oliver MSA and Dave Floyd strategies, also from standalone pastes (2026-11-16): `oliver_msa`, `oliver_aged_zero_cross`, `oliver_dual_confirm`, `break_retest`, `sr_levels` (`trend_pullback` is in `proprietary.*`) |
| `strategies/registry.*` | The strategy list (counterpart of Rust `strategy_config.rs`) |
| `strategies/proprietary.*` | The "good" verdict set — **gitignored, local only**: every strategy that was verdict-good in the LC and/or SC full-field testing runs of 2026-11-16 (35 functions, 41 registered names). See `proprietary.h` |
| `archive/` | The original single-file version, kept for reference |

### Adding a strategy

1. Define it in the appropriate `strategies/<module>.cpp`, following the
   house style: `BuySell name(const Frame& df, double param)`, `param <= 0`
   selects the strategy's default, signals detected at bar *i* are written
   to bar *i+1*.
2. Declare it in that module's header.
3. Add one line to `strategies/registry.cpp`.

## Correctness notes

Deliberate deviations from the Rust original (also documented at the top of
`backtester.h`):

- **Max drawdown** is measured on the cumulative P&L curve (Rust used the
  raw per-bar result array). Calmar and recovery factor follow from that;
  recovery factor uses net profit, not gross.
- **Profit per trade** is net profit per trade (Rust divided gross profit
  by trades).
- **Profit factor** is 999 when there are profits and no losses (Rust
  reported 0.0, which also sorted all-winning strategies last).
- **SMA off-by-one fixed**: the first valid value is at index
  lookback − 1 (Rust's loop never emitted the first full window).
- **Missing bars**: strategies skip bars with a missing close rather than
  treating them as 0.
- **MFPR tweezers body checks**: the Rust checks are signed, which makes
  one of the two small-body checks in each branch vacuous; the port
  checks the previous candle's body with `fabs()` and the current
  candle's directionally (see the header of `strategies/mfpr.cpp`).
- **Dead sell branches fixed in three trend strategies**: in
  `elder_impulse_2` the Rust sell required the MACD line to be both
  below and above zero on the same bar; in `tf6_supertrend_flip` the
  sell condition was identical to the buy condition (and sat in the
  else-if); in `donchian_indicator` (named
  `donchian_indicator_inverse` in the Rust) the "sell" was not a
  cross at all — both closes above the median — so it fired on any
  bar spent above the median. Each sell is now the mirror of its buy.
- **Donchian names swapped (2026-11-16)**: in the Rust,
  `donchian_indicator` is the mean-reversion version (buys crosses
  *down* through the Donchian median) and `donchian_indicator_inverse`
  is the classic breakout (buys crosses *up*). The port swaps the two
  implementations so each name matches its behaviour. The C++ names
  therefore diverge from the Rust names — and from C++ testing files
  written before the swap — until the same swap is made in the Rust.
- **MFPR tower**: the Rust bearish branch required `cl > op` and
  `(op - cl) > body` at once — impossible, so it never fired. Fixed
  to `cl < op`, mirroring the bullish branch.
- **MFPR candlestick_double_trouble**: the Rust sell branch guards on
  the *buy* array instead of the sell array; fixed to guard its own
  side, like every sibling function.
- **Stochastic barrier scale (bots)**: the inline %K in
  `contrarian_stochastic_divergences` / `_duration` / `_extremes` is
  a 0–1 series, but the Rust barriers are the RSI versions' 75/25 and
  80/20 — the buy barriers passed vacuously and the sell barriers
  never. Scaled to 0.75/0.25 and 0.80/0.20 in the port.
- **Dead bearish branches in three bots patterns**: `pattern_engulfing`
  and `pattern_three_methods` test the bearish body with the bullish
  sign ((cl − op) ≥ body, resp. (op − cl) > body, on a bar moving the
  other way), and `pattern_marubozu`'s bearish branch repeats the
  bullish wick pair, requiring the close to sit at the high on a down
  bar. All three fixed to their mirrors.
- **Flagged, ported as written**: `inside_up_down`'s buy branch
  contradicts itself (`cl_1` both below and above `op_2`, plus
  `op > op`) and can never fire, but the intended form is not
  determined by the mirror, so it awaits a decision. The
  `quintuplets` sell branch flips only the current bar's direction
  checks, leaving its earlier-bar body checks vacuous — suspect, not
  proven. `strategy_config.rs` also registers an `mfpr::spinning_top`
  that does not exist in the `mfpr.rs` source (only
  `spinning_top_orig` does), so it is not ported.
- **Win/loss ratio**: winning trades / losing trades by count, matching
  the name. The Rust formula was avg gain / avg loss — an exact
  duplicate of risk/reward. With no losing trades it takes the same
  999 cap as profit factor. This changes the meaning of the
  `win_loss_ratio` column in C++-written testing files and score rows;
  the column name and format are unchanged.

- **Approach 2 is the canonical summary basis (2026-11-17)**: the
  Rust summary pooled approach 1 and approach 2 as two samples per
  ticker. The C++ summary table, testing CSV, verdicts, and downstream
  score metrics now use only approach 2 (`_se`: only the opposing
  signal closes a position). Consequently N is one sample per ticker,
  and breadth is the percentage of tickers with positive approach-2
  expectancy. Since 2026-11-18 approach 1 is not computed at all —
  the per-ticker tables show approach 2 and its long-only variant
  instead. Existing testing CSVs retain their pooled values
  until they are regenerated.

- **Long-only summary rows (2026-11-18)**: every strategy also gets a
  `<name>_lo` row — the same approach-2 accounting over the long
  trades only, so a sell closes a long but never opens a short. The
  approach-2 engine pass tracks longs and shorts in separate arrays,
  so the long-only metrics are exact. The `_lo` rows appear in the
  printed summary and the testing CSV, each with its own verdict;
  scoring looks metrics up by real strategy name, so `_lo` rows never
  contribute to score rows. The summary sort is unchanged (verdict,
  then profit factor), so a strategy's two rows are not necessarily
  adjacent — `grep <name> final/stocks_testing.csv` shows both.

Kept as system conventions: per-bar P&L in price points (not returns),
Sharpe/Sortino computed over the full zero-filled result array, the 999
profit-factor cap, and null opens read as 0.0 (the price queries exclude
tickers with null adjusted columns, so this cannot arise on real data).

Added metrics with no Rust counterpart: median trade, expectancy
t-stat, and max consecutive losses per ticker, plus breadth in the
summary (the % of tickers whose approach-2 expectancy is positive). They
appear in the printed per-ticker tables and the printed summary only —
the testing CSV and the ClickHouse `strategy` table keep the exact
Rust formats, which have no columns for them.

The printed summary ends with a **verdict** column: a strategy is
`good` when its mean expectancy is positive *and* its mean expectancy
t-stat is at least 2.0, otherwise `bad`; a count of good strategies is
printed under the table. `--min-tstat` moves the bar. The summary is
sorted verdict-first, then profit factor descending, so the good rows
sit at the top of both the table and the testing file. The verdict is
derived from the row's fields — nothing extra is stored.

One open question: RSI smoothing uses the EMA-style factor 2/(N+1), as in
the Rust code; textbook Wilder RSI uses 1/N.

## Status

151 registry entries are ported: all of `bots.rs`, all of `mfpr.rs`,
and all of `trend_following.rs` — every strategy in the three signal
files — plus `pattern_td_waldo_2_outside` and `pattern_td_waldo_5_rev`,
which `bots.rs` defines but `strategy_config.rs` does not register,
plus the six DeMark strategies in `strategies/demark.*` and the six
Oliver/Floyd strategies in `strategies/other.*` (neither has a
Rust-file counterpart; the two Donchian implementations were also
swapped on 2026-11-16 so their names match their behaviour — see the
correctness notes).
The only registered name still missing is `mfpr::spinning_top`, whose
source is not in the pasted `mfpr.rs`. The port also includes the 1% and 2%
match-tolerance variants of `barrier` and `mirror` — for those two the
strategy param is the tolerance as a fraction of the close, replacing
the 0.5% default, registered as `barrier_1pct`, `barrier_2pct`,
`mirror_1pct`, `mirror_2pct` so a run compares all three side by
side), and the full `technical.rs` helper
library is in place under `strategies/technical.*`, so strategies that
build on those indicators can now be ported directly. Combined
universes (`LC`, `SC`, `MC`, `Micro`, `Stocks`) load their sub-batches
in one run, labelled with the combined name. Not yet ported:
the remaining strategies (they live in the Rust repo's gitignored
`src/signals/` files and are ported one file at a time), the
per-ticker sized engine (`backtest_performance_sized` in the Rust
lib.rs — distinct from the portfolio backtest, which was ported on
2026-11-17 as `portfolio.*` plus the `--portfolio` mode), and the score CSV file
output that Rust's `score()` also writes.

On 2026-11-16 the strategies that earned a "good" verdict (mean
expectancy > 0 and mean expectancy t-stat ≥ 2.0) in the LC and/or SC
full-field testing runs were moved into `strategies/proprietary.*` —
35 functions covering 41 registered names — so the file can be
gitignored (see `.gitignore`) and kept out of the public repo, the
same treatment the Rust repo gives its signal files. The move is
verbatim: implementations, notes and registry entries are unchanged,
and the demo output is identical before and after. Five SC-only "good"
strategies (td_lines, hammer, h, pattern_three_line_strike,
pattern_td_waldo_2) were left in their origin modules: their SC
statistics are artifact-scale (million-point expectancies, mean
t-stats up to 2.3e11) and look like bad price data rather than signal,
pending a data-quality filter in the loader.
