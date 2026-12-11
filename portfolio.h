// ============================================================================
//  portfolio.h — the portfolio backtest: a port of the Rust
//  portfolio_backtest binary and its portfolio_accounting module
//  (src/portfolio_backtest.rs + src/portfolio_accounting.rs), added
//  2026-11-17. Where the main backtester answers "how does each signal
//  do per ticker", this answers "what happens if I actually trade the
//  signals as one portfolio": a fixed number of equal-weight slots,
//  filled from the main backtester's decision files, with a stop-loss,
//  next-day execution, optional monthly rebalancing, and full cash
//  accounting (positions, transactions, realized/unrealized P&L, daily
//  snapshots, performance summary).
//
//  Dates inside this module are int day counts (days since 1970-01-01,
//  proleptic Gregorian); "YYYY-MM-DD" strings convert at the edges via
//  date_to_days / days_to_date. The Rust code uses chrono::NaiveDate,
//  whose arithmetic is the same calendar.
// ============================================================================
#pragma once

#include "backtester.h"

#include <map>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
//  Civil-date helpers (Howard Hinnant's algorithms; exact for all dates
//  in the data). date_to_days throws std::runtime_error on a malformed
//  or impossible date.
// ---------------------------------------------------------------------------
int date_to_days(const std::string& ymd);
std::string days_to_date(int days);
void days_to_ymd(int days, int& year, int& month, int& day);

// ---------------------------------------------------------------------------
//  Accounting records — the Rust portfolio_accounting structs, field for
//  field. Money is f64 throughout, as in the Rust code.
// ---------------------------------------------------------------------------
struct PfPosition {
    std::string ticker;
    double shares = 0.0;
    double avg_cost_basis = 0.0;  // includes buy commissions
    double total_cost = 0.0;
    double current_price = 0.0;
    double current_value = 0.0;
    double unrealized_pnl = 0.0;
    double unrealized_pnl_pct = 0.0;
    int entry_date = 0;        // day count
    int last_update_date = 0;  // day count
};

struct PfTransaction {
    std::size_t transaction_id = 0;
    int date = 0;  // day count
    std::string ticker;
    bool is_buy = true;  // Rust TransactionType::Buy / Sell
    double shares = 0.0;
    double price = 0.0;
    double gross_amount = 0.0;
    double commission = 0.0;   // flat per transaction, as in the Rust code
    double net_amount = 0.0;   // buy: gross + commission; sell: gross - commission
    double cash_impact = 0.0;  // buy: -net_amount; sell: +net_amount
};

struct PfSnapshot {
    int date = 0;  // day count
    double cash_balance = 0.0;
    double equity_value = 0.0;
    double total_value = 0.0;
    std::size_t position_count = 0;
    double total_unrealized_pnl = 0.0;
    double total_realized_pnl_to_date = 0.0;
    double daily_return_pct = 0.0;
};

// One position's state at a daily snapshot, recorded by
// take_daily_snapshot (2026-11-19, no Rust counterpart). This is the
// holdings history the factor attribution tool consumes: the snapshot's
// positions valued at that day's prices, weight = value / total_value
// (cash makes up the remainder, so weights sum to the equity share).
struct PfHolding {
    int date = 0;  // day count
    std::string ticker;
    double shares = 0.0;
    double price = 0.0;
    double value = 0.0;
    double weight = 0.0;
};

struct PfCashFlow {
    int date = 0;  // day count
    std::string description;
    double amount = 0.0;
    double cash_balance_after = 0.0;
};

struct PfRealizedPnl {
    int close_date = 0;  // day count
    std::string ticker;
    int entry_date = 0;  // day count
    double entry_price = 0.0;  // the position's avg cost basis
    double exit_price = 0.0;
    double shares = 0.0;
    double gross_proceeds = 0.0;
    double total_cost = 0.0;  // cost attributed to the shares sold
    double sell_commission = 0.0;
    double net_pnl = 0.0;
    double pnl_pct = 0.0;
    long long holding_days = 0;
};

struct PfUnrealizedPnl {
    int as_of_date = 0;  // day count
    std::string ticker;
    double shares = 0.0;
    double cost_basis = 0.0;
    double current_price = 0.0;
    double current_value = 0.0;
    double unrealized_pnl = 0.0;
    double unrealized_pnl_pct = 0.0;
};

struct PfPerformanceSummary {
    double initial_value = 0.0;
    double final_value = 0.0;
    double total_return_pct = 0.0;
    double cagr = 0.0;
    double total_realized_pnl = 0.0;
    double total_unrealized_pnl = 0.0;
    double total_commissions = 0.0;
    std::size_t total_trades = 0;  // closed trades (realized P&L entries)
    std::size_t winning_trades = 0;
    std::size_t losing_trades = 0;
    double win_rate_pct = 0.0;
    double avg_win_pct = 0.0;
    double avg_loss_pct = 0.0;
    double profit_factor = 0.0;
    double max_drawdown_pct = 0.0;
    double sharpe_ratio = 0.0;
    double avg_holding_days = 0.0;
    long long max_holding_days = 0;
    long long min_holding_days = 0;
};

// ---------------------------------------------------------------------------
//  PortfolioAccounting — the Rust PortfolioAccounting. Positions live in
//  a std::map keyed by ticker, so iteration is in ticker order: the Rust
//  code sorts by ticker before summing values "for deterministic
//  floating-point result", and the map gives that for free.
//
//  The execute_* functions return false on a rejected order (the Rust
//  Result::Err cases: non-positive shares/price, negative commission,
//  insufficient cash, no such position, oversell) and set last_error;
//  the simulation ignores failures exactly where the Rust code does
//  (`if let Ok(...)`).
// ---------------------------------------------------------------------------
class PortfolioAccounting {
public:
    explicit PortfolioAccounting(double initial_cash);

    bool execute_buy(int date, const std::string& ticker, double shares,
                     double price, double commission);
    bool execute_sell(int date, const std::string& ticker, double price,
                      double commission);  // full position
    bool execute_sell_shares(int date, const std::string& ticker, double shares,
                             double price, double commission);

    void mark_to_market(int date, const std::map<std::string, double>& prices);
    void take_daily_snapshot(int date);

    double get_cash_balance() const { return cash_balance; }
    double get_equity_value() const;
    double get_total_value() const { return cash_balance + get_equity_value(); }
    std::size_t get_position_count() const { return positions.size(); }
    bool has_position(const std::string& ticker) const {
        return positions.find(ticker) != positions.end();
    }
    const PfPosition* get_position(const std::string& ticker) const;
    std::vector<const PfPosition*> get_all_positions() const;  // ticker order
    double get_position_weight(const std::string& ticker) const;  // -1 if none
    std::vector<PfUnrealizedPnl> get_unrealized_pnl() const;

    PfPerformanceSummary calculate_performance_summary() const;

    // The Rust save_all_reports: creates the directory and writes
    // transactions.csv, positions.csv, realized_pnl.csv,
    // daily_snapshots.csv, cash_flows.csv and performance_summary.json
    // into it, plus holdings.csv (the per-snapshot holdings history; no
    // Rust counterpart). (Files whose record list is empty are skipped,
    // as in the Rust savers — transactions.csv is always written.)
    // Throws std::runtime_error on an I/O failure.
    void save_all_reports(const std::string& dir) const;

    // State, public as in the Rust struct.
    double cash_balance;
    double initial_cash;
    std::map<std::string, PfPosition> positions;
    std::vector<PfTransaction> transactions;
    std::vector<PfSnapshot> daily_snapshots;
    std::vector<PfHolding> holdings_history;
    std::vector<PfCashFlow> cash_flows;
    std::vector<PfRealizedPnl> realized_pnl;
    std::string last_error;

private:
    void update_position_on_buy(const std::string& ticker, double shares,
                                double price, double commission, int date);
    void record_cash_flow(int date, const std::string& description, double amount);
    double calculate_cagr() const;
    double calculate_max_drawdown() const;
    double calculate_sharpe_ratio() const;
};

// A compact plain-text rendering of the summary (the Rust version draws
// a Unicode box; the numbers are the same).
void print_pf_performance_summary(const PfPerformanceSummary& summary);

// ---------------------------------------------------------------------------
//  The simulation — the Rust binary's backtest_portfolio().
// ---------------------------------------------------------------------------
struct PfSignal {
    std::string ticker;
    std::string strategy;  // the decision file's strategy column
    std::string date;      // "YYYY-MM-DD"
    std::string action;    // "buy" / "sell" (lowercase)
};

struct PortfolioOptions {
    double initial_cash = 10000.0;   // hardcoded in the Rust binary
    int portfolio_size = 20;         // maximum simultaneous positions
    std::string priority_strategy;   // ranking counts only this strategy
                                     // (vote mode: tie-break only, may be empty)
    int vote_threshold = 0;          // 0 = off; >= 1: ensemble voting — a
                                     // ticker enters when >= vote_threshold
                                     // distinct listed strategies vote buy in
                                     // the window, and a position exits when
                                     // >= vote_threshold vote sell that day
    int vote_exit_threshold = 0;     // exit votes needed; 0 = use
                                     // vote_threshold. The entry veto uses
                                     // this threshold too: a ticker with a
                                     // qualifying sell vote is not bought
    bool vote_net = false;           // vote mode variant: a ticker
                                     // qualifies when its distinct buy
                                     // votes minus its distinct sell
                                     // votes over the window reach
                                     // vote_threshold, ranked by that
                                     // net count; no separate veto
                                     // (sells already subtract)
    double stop_loss_pct = 0.10;     // 0 disables
    int stale_exit_days = 5;         // exit a position whose price has
                                     // not changed for this many straight
                                     // trading days, or that has had no
                                     // price data for this many trading
                                     // days (delisted / frozen feed);
                                     // 0 disables
    double commission = 0.50;        // flat per transaction
    std::string start_date;          // "YYYY-MM-DD"; empty = no filter
    bool rebalance = false;          // monthly, sell-only trims
    double rebalance_threshold = 0.10;
    int lookback_days = 1;           // buy-signal window, calendar days
    int min_buy_signals = 1;         // signals in window required to qualify
    bool verbose = false;            // print each executed trade
    bool fractional_shares = false;  // sleeve mode: size a position as
                                     // total_value / portfolio_size with
                                     // no whole-share floor, so a book's
                                     // result does not depend on its cash
                                     // level (a live fractional-share
                                     // account behaves this way)
    bool next_trading_day = false;   // sleeve mode: execute buy/sell
                                     // signals at the close of the next
                                     // day the ticker actually trades,
                                     // instead of the Rust next-calendar-
                                     // day rule under which a Friday
                                     // order dies (no Saturday price) —
                                     // for event strategies that print
                                     // one sell row, that left positions
                                     // open for years, clogging slots
};

// Reads every *_decisions.csv in a folder (the main backtester's
// testing-mode output: output/testing_<universe>_<date>/), columns
// ticker,strategy,date,action. The --signals filter matches the name
// derived from the FILENAME (the part after the first underscore), as
// in the Rust reader; the ticker filter matches the uppercased ticker
// column. Returns the signals sorted by (date, ticker, strategy,
// action). Throws std::runtime_error if the folder does not exist.
std::vector<PfSignal> read_decision_files(
    const std::string& folder,
    const std::vector<std::string>* ticker_filter,
    const std::vector<std::string>* signal_list);

// Collapses a signal list to fresh events, per (ticker, strategy): a
// buy row is kept only when the strategy is not already long that
// ticker (a state strategy prints a buy row on every bar its buy
// condition holds — only the first is an event), and a sell row only
// when it is. Mirrors the per-ticker engine's own accounting, where a
// position opens on the first buy bar and closes on the first sell
// bar. Input must be date-ordered per (ticker, strategy), as
// read_decision_files returns. Used by --vote-events.
std::vector<PfSignal> events_only(const std::vector<PfSignal>& signals);

// Runs the simulation. `prices` maps "YYYY-MM-DD" -> ticker -> close
// (the Rust price load: max(adjClose) per date for equities, max(close)
// for crypto). Only dates that carry signals are processed — stop-loss
// checks, mark-to-market and snapshots happen on those dates alone,
// as in the Rust loop.
PortfolioAccounting run_portfolio_backtest(
    const PortfolioOptions& opts, std::vector<PfSignal> signals,
    const std::map<std::string, std::map<std::string, double>>& prices);

// Writes the main backtester's decisions as decision files — one
// {ticker}_{strategy}_decisions.csv per ticker/strategy with at least
// one decision, columns ticker,strategy,date,action — into `dir`
// (created if needed). This is the testing-mode file layout the Rust
// save_backtest() writes and read_decision_files() consumes, so a C++
// testing run can feed a C++ (or Rust) portfolio run.
void write_decision_files(const std::string& dir,
                          const std::vector<Frame>& frames,
                          const std::vector<FrameResults>& all_results);
