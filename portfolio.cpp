// ============================================================================
//  portfolio.cpp — see portfolio.h. A port of the Rust
//  src/portfolio_accounting.rs and the simulation loop of
//  src/portfolio_backtest.rs, with the Rust semantics preserved:
//
//  - Commission is a FLAT amount per transaction, added to a buy's cost
//    (so it is inside the average cost basis) and subtracted from a
//    sell's proceeds.
//  - A position's cost basis is total_cost / shares with commissions
//    included; a partial sell attributes cost pro-rata by shares.
//  - Snapshots exist only for processed dates (the simulation only
//    visits dates that carry signals).
//  - CAGR runs from the FIRST snapshot's total value (not the initial
//    cash) to the last, over calendar days / 365.25.
//  - Sharpe uses the snapshots' consecutive returns in percent,
//    population variance, annualized by sqrt(252).
//  - Profit factor is computed from the per-trade P&L PERCENTAGES
//    (sum of winning pnl_pct over sum of |losing pnl_pct|), not from
//    dollar P&L — as written in the Rust calculate_performance_summary.
//    Flagged in the README; changing it would move every reported
//    number away from the Rust runs.
// ============================================================================

#include "portfolio.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace {

// Shortest round-trip formatting, matching the testing-CSV writer's
// convention (std::to_chars) and close to what polars/serde emit.
std::string fmt_num(double v) {
    if (std::isnan(v)) return "NaN";
    if (std::isinf(v)) return v > 0 ? "inf" : "-inf";
    char buf[64];
    const auto res = std::to_chars(buf, buf + sizeof buf, v);
    return std::string(buf, res.ptr);
}

// Rust's f64 Display, for the cash-flow descriptions: integral values
// print without a decimal point ("100"), others shortest-form.
std::string fmt_rust_f64(double v) { return fmt_num(v); }

std::string fmt_money2(double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.2f", v);
    return buf;
}

bool leap_year(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

}  // namespace

// ---------------------------------------------------------------------------
//  Civil-date helpers (Hinnant's days_from_civil / civil_from_days).
// ---------------------------------------------------------------------------
int date_to_days(const std::string& ymd) {
    if (ymd.size() != 10 || ymd[4] != '-' || ymd[7] != '-')
        throw std::runtime_error("bad date (want YYYY-MM-DD): " + ymd);
    int y, m, d;
    try {
        y = std::stoi(ymd.substr(0, 4));
        m = std::stoi(ymd.substr(5, 2));
        d = std::stoi(ymd.substr(8, 2));
    } catch (...) {
        throw std::runtime_error("bad date (want YYYY-MM-DD): " + ymd);
    }
    static const int kDaysInMonth[] = {31, 28, 31, 30, 31, 30,
                                       31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12) throw std::runtime_error("bad month in date: " + ymd);
    const int dim = kDaysInMonth[m - 1] + (m == 2 && leap_year(y) ? 1 : 0);
    if (d < 1 || d > dim) throw std::runtime_error("bad day in date: " + ymd);
    y -= m <= 2 ? 1 : 0;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153u * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int>(doe) - 719468;
}

void days_to_ymd(int days, int& year, int& month, int& day) {
    const int z = days + 719468;
    const int era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int y = static_cast<int>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    day = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    month = static_cast<int>(mp + (mp < 10 ? 3 : -9));
    year = y + (month <= 2 ? 1 : 0);
}

std::string days_to_date(int days) {
    int y, m, d;
    days_to_ymd(days, y, m, d);
    char buf[16];
    std::snprintf(buf, sizeof buf, "%04d-%02d-%02d", y, m, d);
    return buf;
}

// ---------------------------------------------------------------------------
//  PortfolioAccounting
// ---------------------------------------------------------------------------
PortfolioAccounting::PortfolioAccounting(double initial_cash_)
    : cash_balance(initial_cash_), initial_cash(initial_cash_) {}

bool PortfolioAccounting::execute_buy(int date, const std::string& ticker,
                                      double shares, double price,
                                      double commission) {
    if (shares <= 0.0) { last_error = "Shares must be positive"; return false; }
    if (price <= 0.0) { last_error = "Price must be positive"; return false; }
    if (commission < 0.0) { last_error = "Commission cannot be negative"; return false; }
    const double gross_amount = shares * price;
    const double net_amount = gross_amount + commission;
    if (net_amount > cash_balance) {
        last_error = "Insufficient cash: need $" + fmt_money2(net_amount) +
                     ", have $" + fmt_money2(cash_balance);
        return false;
    }
    cash_balance -= net_amount;
    update_position_on_buy(ticker, shares, price, commission, date);
    transactions.push_back(PfTransaction{transactions.size(), date, ticker, true,
                                         shares, price, gross_amount, commission,
                                         net_amount, -net_amount});
    record_cash_flow(date,
                     "Buy " + fmt_rust_f64(shares) + " shares of " + ticker +
                         " @ $" + fmt_money2(price),
                     -net_amount);
    return true;
}

bool PortfolioAccounting::execute_sell(int date, const std::string& ticker,
                                       double price, double commission) {
    const auto it = positions.find(ticker);
    if (it == positions.end()) {
        last_error = "No position in " + ticker;
        return false;
    }
    return execute_sell_shares(date, ticker, it->second.shares, price, commission);
}

bool PortfolioAccounting::execute_sell_shares(int date, const std::string& ticker,
                                              double shares, double price,
                                              double commission) {
    if (shares <= 0.0) { last_error = "Shares must be positive"; return false; }
    if (price <= 0.0) { last_error = "Price must be positive"; return false; }
    if (commission < 0.0) { last_error = "Commission cannot be negative"; return false; }
    const auto it = positions.find(ticker);
    if (it == positions.end()) {
        last_error = "No position in " + ticker;
        return false;
    }
    const PfPosition position = it->second;  // copy, as the Rust code clones
    if (shares > position.shares) {
        last_error = "Cannot sell " + fmt_rust_f64(shares) + " shares of " + ticker +
                     ", only have " + fmt_rust_f64(position.shares);
        return false;
    }
    const double gross_amount = shares * price;
    const double net_amount = gross_amount - commission;
    cash_balance += net_amount;

    const double proportion = shares / position.shares;
    const double cost_for_shares = position.total_cost * proportion;
    realized_pnl.push_back(PfRealizedPnl{
        date, ticker, position.entry_date, position.avg_cost_basis, price,
        shares, gross_amount, cost_for_shares, commission,
        net_amount - cost_for_shares,
        ((net_amount / cost_for_shares) - 1.0) * 100.0,
        static_cast<long long>(date - position.entry_date)});

    if (shares >= position.shares) {
        positions.erase(it);
    } else {
        PfPosition& pos = positions[ticker];
        pos.shares -= shares;
        pos.total_cost -= cost_for_shares;
        pos.current_value = pos.shares * price;
        pos.unrealized_pnl = pos.current_value - pos.total_cost;
        pos.unrealized_pnl_pct = (pos.unrealized_pnl / pos.total_cost) * 100.0;
        pos.last_update_date = date;
    }

    transactions.push_back(PfTransaction{transactions.size(), date, ticker, false,
                                         shares, price, gross_amount, commission,
                                         net_amount, net_amount});
    record_cash_flow(date,
                     "Sell " + fmt_rust_f64(shares) + " shares of " + ticker +
                         " @ $" + [&] {
                             char buf[64];
                             std::snprintf(buf, sizeof buf, "%.4f", price);
                             return std::string(buf);
                         }(),
                     net_amount);
    return true;
}

void PortfolioAccounting::update_position_on_buy(const std::string& ticker,
                                                 double shares, double price,
                                                 double commission, int date) {
    const auto it = positions.find(ticker);
    if (it == positions.end()) {
        PfPosition pos;
        pos.ticker = ticker;
        pos.shares = shares;
        pos.total_cost = shares * price + commission;
        pos.avg_cost_basis = pos.total_cost / shares;
        pos.current_price = price;
        pos.current_value = shares * price;
        pos.unrealized_pnl = -commission;
        pos.unrealized_pnl_pct = -(commission / (shares * price)) * 100.0;
        pos.entry_date = date;
        pos.last_update_date = date;
        positions.emplace(ticker, pos);
        return;
    }
    PfPosition& pos = it->second;
    pos.shares += shares;
    pos.total_cost += shares * price + commission;
    pos.avg_cost_basis = pos.total_cost / pos.shares;
    pos.current_price = price;
    pos.current_value = pos.shares * price;
    pos.unrealized_pnl = pos.current_value - pos.total_cost;
    pos.unrealized_pnl_pct = (pos.unrealized_pnl / pos.total_cost) * 100.0;
    pos.last_update_date = date;
}

void PortfolioAccounting::mark_to_market(
    int date, const std::map<std::string, double>& prices) {
    for (auto& [ticker, pos] : positions) {
        const auto it = prices.find(ticker);
        if (it == prices.end()) continue;  // stale price kept, as in Rust
        pos.current_price = it->second;
        pos.current_value = pos.shares * it->second;
        pos.unrealized_pnl = pos.current_value - pos.total_cost;
        pos.unrealized_pnl_pct = (pos.unrealized_pnl / pos.total_cost) * 100.0;
        pos.last_update_date = date;
    }
}

void PortfolioAccounting::take_daily_snapshot(int date) {
    PfSnapshot snap;
    snap.date = date;
    snap.cash_balance = cash_balance;
    snap.equity_value = get_equity_value();
    snap.total_value = cash_balance + snap.equity_value;
    snap.position_count = positions.size();
    double unreal = 0.0;
    for (const auto& [ticker, pos] : positions) unreal += pos.unrealized_pnl;
    snap.total_unrealized_pnl = unreal;
    double realized = 0.0;
    for (const PfRealizedPnl& p : realized_pnl) realized += p.net_pnl;
    snap.total_realized_pnl_to_date = realized;
    const double prev = daily_snapshots.empty() ? initial_cash
                                                : daily_snapshots.back().total_value;
    snap.daily_return_pct = (snap.total_value / prev - 1.0) * 100.0;
    daily_snapshots.push_back(snap);
    // Holdings history for factor attribution: this snapshot's positions
    // at their marked prices, weight against the snapshot total value.
    for (const auto& [ticker, pos] : positions) {
        PfHolding h;
        h.date = date;
        h.ticker = ticker;
        h.shares = pos.shares;
        h.price = pos.current_price;
        h.value = pos.current_value;
        h.weight = snap.total_value > 0.0 ? pos.current_value / snap.total_value
                                           : 0.0;
        holdings_history.push_back(h);
    }
}

void PortfolioAccounting::record_cash_flow(int date, const std::string& description,
                                           double amount) {
    cash_flows.push_back(PfCashFlow{date, description, amount, cash_balance});
}

double PortfolioAccounting::get_equity_value() const {
    double sum = 0.0;
    for (const auto& [ticker, pos] : positions) sum += pos.current_value;
    return sum;
}

const PfPosition* PortfolioAccounting::get_position(const std::string& ticker) const {
    const auto it = positions.find(ticker);
    return it == positions.end() ? nullptr : &it->second;
}

std::vector<const PfPosition*> PortfolioAccounting::get_all_positions() const {
    std::vector<const PfPosition*> out;
    for (const auto& [ticker, pos] : positions) out.push_back(&pos);
    return out;
}

double PortfolioAccounting::get_position_weight(const std::string& ticker) const {
    const PfPosition* pos = get_position(ticker);
    if (!pos) return -1.0;
    const double total = get_total_value();
    return total > 0.0 ? pos->current_value / total : -1.0;
}

std::vector<PfUnrealizedPnl> PortfolioAccounting::get_unrealized_pnl() const {
    std::vector<PfUnrealizedPnl> out;
    for (const auto& [ticker, pos] : positions)
        out.push_back(PfUnrealizedPnl{pos.last_update_date, ticker, pos.shares,
                                      pos.avg_cost_basis, pos.current_price,
                                      pos.current_value, pos.unrealized_pnl,
                                      pos.unrealized_pnl_pct});
    return out;
}

// ---------------------------------------------------------------------------
//  Performance summary — the Rust calculate_performance_summary and its
//  three helpers, as written (see the file header for the profit-factor
//  note).
// ---------------------------------------------------------------------------
PfPerformanceSummary PortfolioAccounting::calculate_performance_summary() const {
    PfPerformanceSummary out;
    out.initial_value = initial_cash;
    out.final_value = get_total_value();
    out.total_return_pct = (out.final_value / initial_cash - 1.0) * 100.0;
    out.cagr = calculate_cagr();
    double realized = 0.0;
    for (const PfRealizedPnl& p : realized_pnl) realized += p.net_pnl;
    out.total_realized_pnl = realized;
    double unreal = 0.0;
    for (const auto& [ticker, pos] : positions) unreal += pos.unrealized_pnl;
    out.total_unrealized_pnl = unreal;
    double commissions = 0.0;
    for (const PfTransaction& t : transactions) commissions += t.commission;
    out.total_commissions = commissions;

    out.total_trades = realized_pnl.size();
    std::vector<double> win_pcts, loss_pcts;
    for (const PfRealizedPnl& p : realized_pnl) {
        if (p.net_pnl > 0.0) { ++out.winning_trades; win_pcts.push_back(p.pnl_pct); }
        else if (p.net_pnl < 0.0) { ++out.losing_trades; loss_pcts.push_back(p.pnl_pct); }
    }
    out.win_rate_pct = out.total_trades > 0
        ? static_cast<double>(out.winning_trades) /
              static_cast<double>(out.total_trades) * 100.0
        : 0.0;
    const auto mean = [](const std::vector<double>& v) {
        double s = 0.0;
        for (double x : v) s += x;
        return v.empty() ? 0.0 : s / static_cast<double>(v.size());
    };
    out.avg_win_pct = mean(win_pcts);
    out.avg_loss_pct = mean(loss_pcts);
    if (!loss_pcts.empty() && out.avg_loss_pct != 0.0)
        out.profit_factor =
            std::fabs(out.avg_win_pct * static_cast<double>(win_pcts.size())) /
            (std::fabs(out.avg_loss_pct) * static_cast<double>(loss_pcts.size()));
    else if (win_pcts.empty())
        out.profit_factor = 0.0;
    else
        out.profit_factor = HUGE_VAL;  // Rust: f64::INFINITY

    out.max_drawdown_pct = calculate_max_drawdown();
    out.sharpe_ratio = calculate_sharpe_ratio();

    long long days_sum = 0;
    for (const PfRealizedPnl& p : realized_pnl) {
        days_sum += p.holding_days;
        out.max_holding_days = std::max(out.max_holding_days, p.holding_days);
        if (&p == &realized_pnl.front() || p.holding_days < out.min_holding_days)
            out.min_holding_days = p.holding_days;
    }
    out.avg_holding_days = realized_pnl.empty()
        ? 0.0
        : static_cast<double>(days_sum) / static_cast<double>(realized_pnl.size());
    return out;
}

double PortfolioAccounting::calculate_cagr() const {
    if (daily_snapshots.size() < 2) return 0.0;
    const PfSnapshot& first = daily_snapshots.front();
    const PfSnapshot& last = daily_snapshots.back();
    const double years = static_cast<double>(last.date - first.date) / 365.25;
    if (years <= 0.0 || first.total_value <= 0.0) return 0.0;
    return (std::pow(last.total_value / first.total_value, 1.0 / years) - 1.0) * 100.0;
}

double PortfolioAccounting::calculate_max_drawdown() const {
    double peak = initial_cash;
    double max_dd = 0.0;
    for (const PfSnapshot& s : daily_snapshots) {
        peak = std::max(peak, s.total_value);
        max_dd = std::max(max_dd, (peak - s.total_value) / peak * 100.0);
    }
    return max_dd;
}

double PortfolioAccounting::calculate_sharpe_ratio() const {
    if (daily_snapshots.size() <= 1) return 0.0;
    std::vector<double> returns;
    for (std::size_t i = 1; i < daily_snapshots.size(); ++i)
        returns.push_back((daily_snapshots[i].total_value /
                               daily_snapshots[i - 1].total_value - 1.0) * 100.0);
    double mean = 0.0;
    for (double r : returns) mean += r;
    mean /= static_cast<double>(returns.size());
    double var = 0.0;
    for (double r : returns) var += (r - mean) * (r - mean);
    var /= static_cast<double>(returns.size());  // population, as in Rust
    const double sd = std::sqrt(var);
    return sd > 0.0 ? (mean / sd) * std::sqrt(252.0) : 0.0;
}

// ---------------------------------------------------------------------------
//  Reports — the Rust save_all_reports (directory semantics: the prefix
//  is a FOLDER; the Rust binary's console text naming the files
//  "<prefix>_transactions.csv" does not match what its own saver
//  writes — the port writes the saver's files and prints real paths).
// ---------------------------------------------------------------------------
namespace {

void write_file_or_throw(const std::string& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("cannot open for writing: " + path);
    out << content;
    if (!out) throw std::runtime_error("failed writing: " + path);
}

// serde_json renders non-finite f64 as null; mirror that in the JSON.
std::string fmt_json_num(double v) {
    return std::isfinite(v) ? fmt_num(v) : std::string("null");
}

}  // namespace

void PortfolioAccounting::save_all_reports(const std::string& dir) const {
    std::filesystem::create_directories(dir);

    {  // transactions.csv — always written, as in Rust
        std::string csv =
            "date,ticker,action,shares,price,gross_amount,commission,net_amount,"
            "cash_impact\n";
        for (const PfTransaction& t : transactions) {
            csv += days_to_date(t.date) + "," + t.ticker + "," +
                   (t.is_buy ? "Buy" : "Sell") + "," + fmt_num(t.shares) + "," +
                   fmt_num(t.price) + "," + fmt_num(t.gross_amount) + "," +
                   fmt_num(t.commission) + "," + fmt_num(t.net_amount) + "," +
                   fmt_num(t.cash_impact) + "\n";
        }
        write_file_or_throw(dir + "/transactions.csv", csv);
    }
    if (!positions.empty()) {  // positions.csv
        std::string csv =
            "ticker,shares,avg_cost_basis,current_price,current_value,"
            "unrealized_pnl,unrealized_pnl_pct\n";
        for (const auto& [ticker, pos] : positions)
            csv += ticker + "," + fmt_num(pos.shares) + "," +
                   fmt_num(pos.avg_cost_basis) + "," + fmt_num(pos.current_price) +
                   "," + fmt_num(pos.current_value) + "," +
                   fmt_num(pos.unrealized_pnl) + "," +
                   fmt_num(pos.unrealized_pnl_pct) + "\n";
        write_file_or_throw(dir + "/positions.csv", csv);
    }
    if (!realized_pnl.empty()) {  // realized_pnl.csv
        std::string csv =
            "ticker,entry_date,exit_date,shares,entry_price,exit_price,net_pnl,"
            "pnl_pct,holding_days\n";
        for (const PfRealizedPnl& p : realized_pnl)
            csv += p.ticker + "," + days_to_date(p.entry_date) + "," +
                   days_to_date(p.close_date) + "," + fmt_num(p.shares) + "," +
                   fmt_num(p.entry_price) + "," + fmt_num(p.exit_price) + "," +
                   fmt_num(p.net_pnl) + "," + fmt_num(p.pnl_pct) + "," +
                   std::to_string(p.holding_days) + "\n";
        write_file_or_throw(dir + "/realized_pnl.csv", csv);
    }
    if (!daily_snapshots.empty()) {  // daily_snapshots.csv
        std::string csv = "date,cash_balance,equity_value,total_value,position_count\n";
        for (const PfSnapshot& s : daily_snapshots)
            csv += days_to_date(s.date) + "," + fmt_num(s.cash_balance) + "," +
                   fmt_num(s.equity_value) + "," + fmt_num(s.total_value) + "," +
                   std::to_string(s.position_count) + "\n";
        write_file_or_throw(dir + "/daily_snapshots.csv", csv);
    }
    if (!holdings_history.empty()) {  // holdings.csv
        std::string csv = "date,ticker,shares,price,value,weight\n";
        for (const PfHolding& h : holdings_history)
            csv += days_to_date(h.date) + "," + h.ticker + "," +
                   fmt_num(h.shares) + "," + fmt_num(h.price) + "," +
                   fmt_num(h.value) + "," + fmt_num(h.weight) + "\n";
        write_file_or_throw(dir + "/holdings.csv", csv);
    }
    if (!cash_flows.empty()) {  // cash_flows.csv (descriptions may hold commas)
        std::string csv = "date,description,amount,cash_balance_after\n";
        for (const PfCashFlow& c : cash_flows) {
            std::string desc = c.description;
            if (desc.find_first_of(",\"") != std::string::npos) {
                std::string quoted = "\"";
                for (char ch : desc) quoted += (ch == '"' ? "\"\"" : std::string(1, ch));
                desc = quoted + "\"";
            }
            csv += days_to_date(c.date) + "," + desc + "," + fmt_num(c.amount) +
                   "," + fmt_num(c.cash_balance_after) + "\n";
        }
        write_file_or_throw(dir + "/cash_flows.csv", csv);
    }
    {  // performance_summary.json — serde_json::to_string_pretty layout
        const PfPerformanceSummary s = calculate_performance_summary();
        const std::string json =
            "{\n"
            "  \"initial_value\": " + fmt_json_num(s.initial_value) + ",\n"
            "  \"final_value\": " + fmt_json_num(s.final_value) + ",\n"
            "  \"total_return_pct\": " + fmt_json_num(s.total_return_pct) + ",\n"
            "  \"cagr\": " + fmt_json_num(s.cagr) + ",\n"
            "  \"total_realized_pnl\": " + fmt_json_num(s.total_realized_pnl) + ",\n"
            "  \"total_unrealized_pnl\": " + fmt_json_num(s.total_unrealized_pnl) + ",\n"
            "  \"total_commissions\": " + fmt_json_num(s.total_commissions) + ",\n"
            "  \"total_trades\": " + std::to_string(s.total_trades) + ",\n"
            "  \"winning_trades\": " + std::to_string(s.winning_trades) + ",\n"
            "  \"losing_trades\": " + std::to_string(s.losing_trades) + ",\n"
            "  \"win_rate_pct\": " + fmt_json_num(s.win_rate_pct) + ",\n"
            "  \"avg_win_pct\": " + fmt_json_num(s.avg_win_pct) + ",\n"
            "  \"avg_loss_pct\": " + fmt_json_num(s.avg_loss_pct) + ",\n"
            "  \"profit_factor\": " + fmt_json_num(s.profit_factor) + ",\n"
            "  \"max_drawdown_pct\": " + fmt_json_num(s.max_drawdown_pct) + ",\n"
            "  \"sharpe_ratio\": " + fmt_json_num(s.sharpe_ratio) + ",\n"
            "  \"avg_holding_days\": " + fmt_json_num(s.avg_holding_days) + ",\n"
            "  \"max_holding_days\": " + std::to_string(s.max_holding_days) + ",\n"
            "  \"min_holding_days\": " + std::to_string(s.min_holding_days) + "\n"
            "}\n";
        write_file_or_throw(dir + "/performance_summary.json", json);
    }
}

void print_pf_performance_summary(const PfPerformanceSummary& s) {
    std::printf("\n=== Portfolio performance summary ===\n");
    std::printf("Initial value:    $%14.2f\n", s.initial_value);
    std::printf("Final value:      $%14.2f\n", s.final_value);
    std::printf("Total return:     %14.2f%%\n", s.total_return_pct);
    std::printf("CAGR:             %14.2f%%\n", s.cagr);
    std::printf("Realized P&L:     $%14.2f\n", s.total_realized_pnl);
    std::printf("Unrealized P&L:   $%14.2f\n", s.total_unrealized_pnl);
    std::printf("Total commissions:$%14.2f\n", s.total_commissions);
    std::printf("Closed trades:    %14zu  (win rate %.1f%%, %zu winning)\n",
                s.total_trades, s.win_rate_pct, s.winning_trades);
    std::printf("Average win:      %14.2f%%\n", s.avg_win_pct);
    std::printf("Average loss:     %14.2f%%\n", s.avg_loss_pct);
    std::printf("Profit factor:    %14.3f\n", s.profit_factor);
    std::printf("Max drawdown:     %14.2f%%\n", s.max_drawdown_pct);
    std::printf("Sharpe ratio:     %14.3f\n", s.sharpe_ratio);
    std::printf("Holding days:     avg %.1f, max %lld, min %lld\n",
                s.avg_holding_days, s.max_holding_days, s.min_holding_days);
}

// ---------------------------------------------------------------------------
//  Decision files — the Rust read_decision_files. The strategy name used
//  for the --signals filter is derived from the FILENAME (the part
//  after the first underscore of "<ticker>_<strategy>_decisions.csv"),
//  while the signals themselves carry the file's strategy column —
//  both as in the Rust reader.
// ---------------------------------------------------------------------------
namespace {

std::string upper_ascii(std::string s) {
    for (char& c : s)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return s;
}
std::string lower_ascii(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}
std::string trim_field(std::string s) {
    const std::size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "";
    const std::size_t e = s.find_last_not_of(" \t\r\n");
    s = s.substr(b, e - b + 1);
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"')
        s = s.substr(1, s.size() - 2);
    return s;
}
std::vector<std::string> split_csv(const std::string& line) {
    std::vector<std::string> out;
    std::string cur;
    bool quoted = false;
    for (const char c : line) {
        if (c == '"') quoted = !quoted;
        if (c == ',' && !quoted) { out.push_back(trim_field(cur)); cur.clear(); }
        else cur += c;
    }
    out.push_back(trim_field(cur));
    return out;
}

}  // namespace

std::vector<PfSignal> read_decision_files(
    const std::string& folder,
    const std::vector<std::string>* ticker_filter,
    const std::vector<std::string>* signal_list) {
    namespace fs = std::filesystem;
    if (!fs::exists(folder))
        throw std::runtime_error("Signal folder does not exist: " + folder);

    std::vector<fs::path> entries;
    for (const auto& e : fs::directory_iterator(folder))
        if (e.is_regular_file()) entries.push_back(e.path());
    std::sort(entries.begin(), entries.end());

    const std::unordered_set<std::string> ticker_set(
        ticker_filter ? ticker_filter->begin() : std::vector<std::string>{}.begin(),
        ticker_filter ? ticker_filter->end() : std::vector<std::string>{}.end());
    const std::unordered_set<std::string> signal_set(
        signal_list ? signal_list->begin() : std::vector<std::string>{}.begin(),
        signal_list ? signal_list->end() : std::vector<std::string>{}.end());

    std::vector<PfSignal> signals;
    const std::string suffix = "_decisions.csv";
    for (const fs::path& path : entries) {
        const std::string filename = path.filename().string();
        if (filename.size() < suffix.size() ||
            filename.compare(filename.size() - suffix.size(), suffix.size(), suffix) != 0)
            continue;
        const std::string full = filename.substr(0, filename.size() - suffix.size());
        const std::size_t us = full.find('_');
        const std::string signal_name =
            us == std::string::npos ? full : full.substr(us + 1);
        if (signal_list && !signal_set.count(signal_name)) continue;

        std::ifstream in(path);
        if (!in) continue;
        std::string line;
        bool header = true;
        while (std::getline(in, line)) {
            if (header) { header = false; continue; }
            if (line.empty()) continue;
            const std::vector<std::string> f = split_csv(line);
            if (f.size() < 4) continue;
            const std::string ticker = upper_ascii(f[0]);
            if (ticker_filter && !ticker_set.count(ticker)) continue;
            try {
                (void)date_to_days(f[2]);  // validity check, as NaiveDate::parse
            } catch (...) {
                continue;
            }
            signals.push_back(PfSignal{ticker, f[1], f[2], lower_ascii(f[3])});
        }
    }
    std::sort(signals.begin(), signals.end(), [](const PfSignal& a, const PfSignal& b) {
        if (a.date != b.date) return a.date < b.date;
        if (a.ticker != b.ticker) return a.ticker < b.ticker;
        if (a.strategy != b.strategy) return a.strategy < b.strategy;
        return a.action < b.action;
    });
    return signals;
}

std::vector<PfSignal> events_only(const std::vector<PfSignal>& signals) {
    std::vector<PfSignal> out;
    out.reserve(signals.size());
    std::map<std::pair<std::string, std::string>, bool> is_long;
    for (const PfSignal& s : signals) {
        bool& lng = is_long[{s.ticker, s.strategy}];
        if (s.action == "buy") {
            if (lng) continue;
            lng = true;
            out.push_back(s);
        } else if (s.action == "sell") {
            if (!lng) continue;
            lng = false;
            out.push_back(s);
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  The simulation — the Rust backtest_portfolio(), step for step:
//    1. stop-losses at today's close;
//    2. sell signals executed at the NEXT CALENDAR day's price;
//    3. buys ranked by priority-strategy signal count over the lookback
//       window, entered at the next calendar day's price, sized at
//       total value / portfolio_size with whole shares;
//    4. mark-to-market + daily snapshot;
//    5. optional monthly rebalance (sell-only trims to equal weight).
//  Remaining positions are liquidated at the last snapshot date's
//  prices with zero commission. Preserved as written (see README):
//  orders whose next calendar day has no price simply die; the ranking
//  only ever contains tickers with at least one priority-strategy buy
//  signal, however many other strategies fired; only dates carrying
//  signals are visited at all. The one deliberate departure is
//  opts.next_trading_day (sleeve mode, 2026-12-10): buy/sell signals
//  execute at the close of the next day the ticker trades instead,
//  because the calendar-day rule left Friday sell signals unexecuted
//  and positions open for years in sleeve books.
//
//  Vote mode (opts.vote_threshold >= 1, added 2026-11-18) replaces the
//  priority-strategy gate with ensemble voting over the listed
//  strategies: a ticker qualifies when at least vote_threshold
//  DISTINCT strategies vote buy within the lookback window and is
//  ranked by that vote count; a held position closes when at least
//  the exit threshold (opts.vote_exit_threshold, defaulting to the
//  entry threshold) distinct strategies vote sell on the same day;
//  and the entry veto likewise follows the exit threshold, so with
//  --vote 2 --vote-exit 1 a lone sell both closes a held position and
//  blocks a fresh buy, exactly as in classic mode. The priority
//  strategy, when named, only breaks ranking ties. With one strategy
//  listed and --vote 1 the mode reduces to the classic behaviour for
//  that strategy.
//
//  Two variants (2026-11-19): --vote-events first collapses the
//  decision rows to fresh events (events_only), so a state strategy
//  that prints a buy row on every bar of an uptrend casts ONE vote,
//  on the day it flips, not one per bar; and opts.vote_net (--vote-net)
//  qualifies a ticker on distinct buy votes MINUS distinct sell votes
//  over the window, ranked by that net count (then by buy votes),
//  with no separate veto — sells subtract instead of blocking.
// ---------------------------------------------------------------------------
PortfolioAccounting run_portfolio_backtest(
    const PortfolioOptions& opts, std::vector<PfSignal> signals,
    const std::map<std::string, std::map<std::string, double>>& prices) {
    PortfolioAccounting portfolio(opts.initial_cash);

    // Prices by day count, plus a per-ticker index for next-day lookups.
    std::map<int, std::map<std::string, double>> by_day;
    std::map<std::string, std::map<int, double>> by_ticker;
    for (const auto& [date_str, day_prices] : prices) {
        int d;
        try { d = date_to_days(date_str); } catch (...) { continue; }
        by_day[d] = day_prices;
        for (const auto& [ticker, close] : day_prices) by_ticker[ticker][d] = close;
    }
    // Execution price for a signal dated `date`: the next calendar
    // day's close (the Rust rule; the order dies when that day has
    // no price), or — opts.next_trading_day, sleeve mode — the
    // close of the next day the ticker actually trades, so a
    // Friday signal executes Monday instead of dying. Returns
    // {execution day, price}, or nothing when no such price exists
    // (e.g. the ticker never trades again).
    const auto exec_price = [&by_ticker, &opts](const std::string& ticker,
                                                int date)
        -> std::optional<std::pair<int, double>> {
        const auto it = by_ticker.find(ticker);
        if (it == by_ticker.end()) return std::nullopt;
        if (!opts.next_trading_day) {
            const auto jt = it->second.find(date + 1);
            if (jt == it->second.end()) return std::nullopt;
            return std::make_pair(date + 1, jt->second);
        }
        const auto jt = it->second.upper_bound(date);
        if (jt == it->second.end()) return std::nullopt;
        return std::make_pair(jt->first, jt->second);
    };

    // Group signals by date, applying the start-date filter.
    int start_filter = 0;
    bool have_start = false;
    if (!opts.start_date.empty()) {
        try {
            start_filter = date_to_days(opts.start_date);
            have_start = true;
        } catch (...) {
            std::fprintf(stderr, "warning: invalid start_date '%s', ignoring\n",
                         opts.start_date.c_str());
        }
    }
    std::map<int, std::vector<PfSignal>> signals_by_date;
    for (const PfSignal& s : signals) {
        int d;
        try { d = date_to_days(s.date); } catch (...) { continue; }
        if (have_start && d < start_filter) continue;
        signals_by_date[d].push_back(s);
    }
    for (auto& [d, day] : signals_by_date)
        std::sort(day.begin(), day.end(), [](const PfSignal& a, const PfSignal& b) {
            if (a.ticker != b.ticker) return a.ticker < b.ticker;
            if (a.strategy != b.strategy) return a.strategy < b.strategy;
            return a.action < b.action;
        });

    // Vote mode: exits (and the entry veto) use their own threshold
    // when one is given, else the entry threshold.
    const int exit_votes_needed =
        opts.vote_exit_threshold > 0 ? opts.vote_exit_threshold
                                     : opts.vote_threshold;

    int last_rebalance = 0;
    bool have_rebalanced = false;

    // The price calendar: every day any ticker has a price, ascending.
    // The stale-price exit measures "trading days without a price"
    // against this calendar.
    std::vector<int> all_days;
    all_days.reserve(by_day.size());
    for (const auto& [d, day_prices] : by_day) {
        (void)day_prices;
        all_days.push_back(d);
    }

    for (const auto& [date, day_signals] : signals_by_date) {
        const auto pit = by_day.find(date);
        if (pit == by_day.end() || pit->second.empty()) continue;
        const std::map<std::string, double>& today = pit->second;

        // 1. Stop-losses.
        if (opts.stop_loss_pct > 0.0) {
            std::vector<std::string> to_close;
            for (const auto& [ticker, pos] : portfolio.positions) {
                const auto px = today.find(ticker);
                if (px == today.end()) continue;
                if (px->second <= pos.avg_cost_basis * (1.0 - opts.stop_loss_pct))
                    to_close.push_back(ticker);
            }
            for (const std::string& ticker : to_close) {
                if (portfolio.execute_sell(date, ticker, today.at(ticker),
                                           opts.commission) &&
                    opts.verbose)
                    std::printf("STOP-LOSS %s on %s: @ $%.2f\n", ticker.c_str(),
                                days_to_date(date).c_str(), today.at(ticker));
            }
        }

        // 1b. Stale-price exits (2026-11-19; no Rust counterpart): a
        //     position is treated as frozen and closed like a stop-loss
        //     when either (a) its close has not changed for
        //     stale_exit_days straight trading days, or (b) it has had
        //     no price observation for stale_exit_days trading days of
        //     the portfolio's calendar — the AGN case: the name was
        //     delisted, its price series simply ends, and without this
        //     rule the position rides at its last marked price forever
        //     because sell signals and the stop-loss only ever see
        //     tickers present in today's price map. Case (b) exits at
        //     the last known price.
        if (opts.stale_exit_days > 0) {
            struct StaleExit {
                std::string ticker;
                double price;
                int count;
                bool no_data;
            };
            std::vector<StaleExit> to_close;
            // Trading days of the whole price calendar on or before
            // today (index of the last one is the "age" baseline).
            const long cal_today =
                std::upper_bound(all_days.begin(), all_days.end(), date) -
                all_days.begin() - 1;
            for (const auto& [ticker, pos] : portfolio.positions) {
                const auto tit = by_ticker.find(ticker);
                if (tit == by_ticker.end()) continue;
                auto it = tit->second.upper_bound(date);
                if (it == tit->second.begin()) continue;
                --it;  // latest observation on or before today
                const long cal_last =
                    std::upper_bound(all_days.begin(), all_days.end(),
                                     it->first) -
                    all_days.begin() - 1;
                const long days_since = cal_today - cal_last;
                if (days_since >= opts.stale_exit_days) {
                    to_close.push_back({ticker, it->second,
                                        static_cast<int>(days_since), true});
                    continue;
                }
                int unchanged = 0;
                auto walk = it;
                while (walk != tit->second.begin()) {
                    const auto prev = std::prev(walk);
                    if (prev->second != walk->second) break;
                    ++unchanged;
                    walk = prev;
                }
                if (unchanged >= opts.stale_exit_days)
                    to_close.push_back({ticker, it->second, unchanged, false});
                (void)pos;
            }
            for (const StaleExit& e : to_close) {
                if (portfolio.execute_sell(date, e.ticker, e.price,
                                           opts.commission) &&
                    opts.verbose)
                    std::printf("STALE-PRICE %s on %s: @ $%.2f (%s %d)\n",
                                e.ticker.c_str(),
                                days_to_date(date).c_str(), e.price,
                                e.no_data ? "no price data for"
                                          : "unchanged closes",
                                e.count);
            }
        }

        // 2. Sell signals, executed at the next calendar day's price.
        //    Classic mode: any listed strategy's sell closes the
        //    position. Vote mode: the day's distinct selling strategies
        //    must reach the threshold.
        if (opts.vote_threshold > 0) {
            std::map<std::string, std::set<std::string>> sell_votes;
            for (const PfSignal& s : day_signals)
                if (s.action == "sell" && portfolio.has_position(s.ticker))
                    sell_votes[s.ticker].insert(s.strategy);
            for (const auto& [ticker, voters] : sell_votes) {
                if (static_cast<int>(voters.size()) < exit_votes_needed)
                    continue;
                if (const auto ex = exec_price(ticker, date)) {
                    if (portfolio.execute_sell(ex->first, ticker, ex->second,
                                               opts.commission) &&
                        opts.verbose)
                        std::printf("SELL-SIGNAL %s on %s: @ $%.2f (%zu votes)\n",
                                    ticker.c_str(),
                                    days_to_date(ex->first).c_str(),
                                    ex->second, voters.size());
                }
            }
        } else {
            for (const PfSignal& s : day_signals) {
                if (s.action != "sell" || !portfolio.has_position(s.ticker)) continue;
                if (const auto ex = exec_price(s.ticker, date)) {
                    if (portfolio.execute_sell(ex->first, s.ticker, ex->second,
                                               opts.commission) &&
                        opts.verbose)
                        std::printf("SELL-SIGNAL %s on %s: @ $%.2f\n",
                                    s.ticker.c_str(),
                                    days_to_date(ex->first).c_str(),
                                    ex->second);
                }
            }
        }

        // 3. Buys, if slots are free.
        const std::size_t count = portfolio.get_position_count();
        const std::size_t slots =
            count < static_cast<std::size_t>(opts.portfolio_size)
                ? static_cast<std::size_t>(opts.portfolio_size) - count
                : 0;
        if (slots > 0) {
            std::vector<PfSignal> window_buys;
            std::unordered_set<std::string> window_sells;
            std::map<std::string, std::set<std::string>> window_sell_votes;
            for (int back = 0; back < opts.lookback_days; ++back) {
                const auto it = signals_by_date.find(date - back);
                if (it == signals_by_date.end()) continue;
                for (const PfSignal& s : it->second) {
                    if (s.action == "buy" && !portfolio.has_position(s.ticker))
                        window_buys.push_back(s);
                    if (s.action == "sell") {
                        window_sells.insert(s.ticker);
                        window_sell_votes[s.ticker].insert(s.strategy);
                    }
                }
            }
            std::vector<std::pair<std::string, std::size_t>> ranked;
            if (opts.vote_threshold > 0) {
                std::map<std::string, std::set<std::string>> buy_votes;
                const std::string prio = opts.priority_strategy;
                if (opts.vote_net) {
                    // Net mode: no veto — a ticker qualifies when its
                    // distinct buy votes minus its distinct sell votes
                    // over the window reach the threshold; ranked by
                    // the net count, then by buy votes.
                    for (const PfSignal& s : window_buys)
                        buy_votes[s.ticker].insert(s.strategy);
                    for (const auto& [ticker, voters] : buy_votes) {
                        int sells = 0;
                        const auto it = window_sell_votes.find(ticker);
                        if (it != window_sell_votes.end())
                            sells = static_cast<int>(it->second.size());
                        const int net =
                            static_cast<int>(voters.size()) - sells;
                        if (net >= opts.vote_threshold)
                            ranked.push_back(
                                {ticker, static_cast<std::size_t>(net)});
                    }
                    std::sort(ranked.begin(), ranked.end(),
                              [&buy_votes, &prio](const auto& a, const auto& b) {
                                  if (a.second != b.second) return a.second > b.second;
                                  const std::size_t ba = buy_votes[a.first].size();
                                  const std::size_t bb = buy_votes[b.first].size();
                                  if (ba != bb) return ba > bb;
                                  if (!prio.empty()) {
                                      const bool pa = buy_votes[a.first].count(prio) > 0;
                                      const bool pb = buy_votes[b.first].count(prio) > 0;
                                      if (pa != pb) return pa > pb;
                                  }
                                  return a.first < b.first;
                              });
                } else {
                    // Vote mode: veto only on a sell vote that meets the
                    // exit threshold, then rank qualifiers by distinct
                    // buy votes (desc).
                    window_buys.erase(
                        std::remove_if(window_buys.begin(), window_buys.end(),
                                       [&window_sell_votes, exit_votes_needed](const PfSignal& s) {
                                           const auto it = window_sell_votes.find(s.ticker);
                                           return it != window_sell_votes.end() &&
                                                  static_cast<int>(it->second.size()) >=
                                                      exit_votes_needed;
                                       }),
                        window_buys.end());
                    for (const PfSignal& s : window_buys)
                        buy_votes[s.ticker].insert(s.strategy);
                    for (const auto& [ticker, voters] : buy_votes)
                        if (static_cast<int>(voters.size()) >= opts.vote_threshold)
                            ranked.push_back({ticker, voters.size()});
                    std::sort(ranked.begin(), ranked.end(),
                              [&buy_votes, &prio](const auto& a, const auto& b) {
                                  if (a.second != b.second) return a.second > b.second;
                                  if (!prio.empty()) {
                                      const bool pa = buy_votes[a.first].count(prio) > 0;
                                      const bool pb = buy_votes[b.first].count(prio) > 0;
                                      if (pa != pb) return pa > pb;
                                  }
                                  return a.first < b.first;
                              });
                }
            } else {
                window_buys.erase(
                    std::remove_if(window_buys.begin(), window_buys.end(),
                                   [&window_sells](const PfSignal& s) {
                                       return window_sells.count(s.ticker) > 0;
                                   }),
                    window_buys.end());
                std::map<std::string, std::size_t> signal_counts;
                for (const PfSignal& s : window_buys) ++signal_counts[s.ticker];
                std::unordered_set<std::string> qualified;
                for (const auto& [ticker, n] : signal_counts)
                    if (n >= static_cast<std::size_t>(opts.min_buy_signals))
                        qualified.insert(ticker);

                // Rank by priority-strategy count (desc), ticker (asc).
                std::map<std::string, std::size_t> priority_counts;
                for (const PfSignal& s : window_buys)
                    if (qualified.count(s.ticker) && s.strategy == opts.priority_strategy)
                        ++priority_counts[s.ticker];
                ranked.assign(priority_counts.begin(), priority_counts.end());
                std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
                    if (a.second != b.second) return a.second > b.second;
                    return a.first < b.first;
                });
            }

            const std::size_t fill = std::min(slots, ranked.size());
            for (std::size_t i = 0; i < fill; ++i) {
                const std::string& ticker = ranked[i].first;
                const auto ex = exec_price(ticker, date);
                if (!ex) continue;
                const double position_value =
                    portfolio.get_total_value() / opts.portfolio_size;
                const double shares =
                    opts.fractional_shares ? position_value / ex->second
                                           : std::floor(position_value /
                                                        ex->second);
                if (shares <= 0.0) continue;
                if (portfolio.execute_buy(ex->first, ticker, shares,
                                          ex->second, opts.commission) &&
                    opts.verbose)
                    std::printf("BUY %s on %s: %.0f shares @ $%.2f\n",
                                ticker.c_str(),
                                days_to_date(ex->first).c_str(), shares,
                                ex->second);
            }
        }

        // 4. Mark-to-market + snapshot.
        portfolio.mark_to_market(date, today);
        portfolio.take_daily_snapshot(date);

        // 5. Monthly rebalance: sell-only trims toward equal weight.
        if (opts.rebalance) {
            int y, m, d;
            days_to_ymd(date, y, m, d);
            bool due = !have_rebalanced;
            if (have_rebalanced) {
                int ly, lm, ld;
                days_to_ymd(last_rebalance, ly, lm, ld);
                due = (y > ly) || (y == ly && m > lm);
            }
            if (due) {
                const std::size_t n = portfolio.get_position_count();
                if (n > 0) {
                    const double target_weight = 1.0 / static_cast<double>(n);
                    const double total = portfolio.get_total_value();
                    std::vector<std::string> tickers;
                    for (const auto& [ticker, pos] : portfolio.positions)
                        tickers.push_back(ticker);
                    for (const std::string& ticker : tickers) {
                        const double weight = portfolio.get_position_weight(ticker);
                        if (weight < 0.0) continue;
                        if (std::fabs(weight - target_weight) <=
                            opts.rebalance_threshold)
                            continue;
                        const PfPosition* pos = portfolio.get_position(ticker);
                        const auto px = today.find(ticker);
                        if (!pos || px == today.end()) continue;
                        const double target_value = target_weight * total;
                        if (pos->current_value <= target_value) continue;
                        const double shares = std::floor(
                            (pos->current_value - target_value) / px->second);
                        if (shares > 0.0)
                            portfolio.execute_sell_shares(date, ticker, shares,
                                                          px->second, opts.commission);
                    }
                }
                last_rebalance = date;
                have_rebalanced = true;
            }
        }
    }

    // Final liquidation at the last snapshot date's prices, no commission.
    if (portfolio.get_position_count() > 0 && !portfolio.daily_snapshots.empty()) {
        const int final_date = portfolio.daily_snapshots.back().date;
        const auto pit = by_day.find(final_date);
        if (pit != by_day.end()) {
            std::vector<std::string> tickers;
            for (const auto& [ticker, pos] : portfolio.positions)
                tickers.push_back(ticker);
            for (const std::string& ticker : tickers) {
                const auto px = pit->second.find(ticker);
                if (px != pit->second.end())
                    portfolio.execute_sell(final_date, ticker, px->second, 0.0);
            }
        }
    }
    return portfolio;
}

// ---------------------------------------------------------------------------
//  Decision writing — the testing-mode half of the Rust save_backtest().
// ---------------------------------------------------------------------------
void write_decision_files(const std::string& dir,
                          const std::vector<Frame>& frames,
                          const std::vector<FrameResults>& all_results) {
    std::filesystem::create_directories(dir);
    for (std::size_t i = 0; i < frames.size(); ++i) {
        for (const auto& [strategy, perf] : all_results[i]) {
            if (perf.decisions.empty()) continue;
            const std::string path =
                dir + "/" + frames[i].ticker + "_" + strategy->name + "_decisions.csv";
            std::string csv = "ticker,strategy,date,action\n";
            for (const Decision& d : perf.decisions)
                csv += frames[i].ticker + "," + strategy->name + "," + d.date +
                       "," + d.action + "\n";
            write_file_or_throw(path, csv);
        }
    }
}
