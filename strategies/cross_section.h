#pragma once
// ---------------------------------------------------------------------------
//  Cross-sectional data shared with strategies.
//
//  Strategy functions see one ticker's Frame at a time, so anything
//  cross-sectional (a universe percentile, say) has to be computed
//  outside them. run_all_frames (backtester.cpp) holds every loaded
//  frame before the thread pool starts; when a selected strategy
//  (or the --gate strategy) is liq_mom, it first builds the table
//  below: for each requested quantile, the per-date cutoff of the
//  trailing-60-day average dollar volume across the loaded frames.
//  Strategies then read the table by date — read-only while the
//  pool runs, so no locking. The table stays empty when no
//  strategy requested it (e.g. the single-frame demo path), and
//  liq_mom emits no signals in that case.
// ---------------------------------------------------------------------------
#include <map>
#include <string>

namespace xsec {

// quantile -> (date -> ADV60 cutoff, in dollars)
inline std::map<double, std::map<std::string, double>>&
adv_cutoff_table() {
    static std::map<double, std::map<std::string, double>> table;
    return table;
}

// Looks up the ADV60 cutoff for `quantile` on `date`. Returns
// false when no table was built for that quantile, or the date
// is absent (no loaded ticker had 60 days of dollar volume
// that day).
inline bool adv_cutoff(double quantile, const std::string& date,
                       double& out) {
    const auto& table = adv_cutoff_table();
    const auto qi = table.find(quantile);
    if (qi == table.end()) return false;
    const auto di = qi->second.find(date);
    if (di == qi->second.end()) return false;
    out = di->second;
    return true;
}


// ---------------------------------------------------------------------------
//  RS-score cutoff table for the VCP strategies (strategies/private.cpp).
//  Minervini's Trend Template requires an IBD-style relative-strength
//  rating of 70 or higher — a cross-sectional percentile, so, like the
//  ADV table above, it is computed outside the strategy functions:
//  run_all_frames builds the per-date 70th-percentile cutoff of the RS
//  score across the loaded frames whenever a vcp_* strategy is
//  selected. The table stays empty otherwise, and the VCP strategies
//  emit no signals in that case (the single-frame demo path included).
// ---------------------------------------------------------------------------

// date -> RS-score cutoff at the 70th percentile that day.
inline std::map<std::string, double>& rs_cutoff_table() {
    static std::map<std::string, double> table;
    return table;
}

// Looks up the RS cutoff for `date`. Returns false when no table was
// built, or the date is absent.
inline bool rs_cutoff(const std::string& date, double& out) {
    const auto& table = rs_cutoff_table();
    const auto di = table.find(date);
    if (di == table.end()) return false;
    out = di->second;
    return true;
}

// The IBD-style RS score, shared by the pre-pass in backtester.cpp and
// the VCP strategy so both compute it identically: the latest quarter
// carries double weight. Ratios, not returns (a stock that doubled
// scores 2.0 on that leg). Callers validate that the closes are
// finite and positive.
inline double rs_score(double c, double c63, double c126, double c189,
                       double c252) {
    return 0.4 * (c / c63) + 0.2 * (c / c126) + 0.2 * (c / c189) +
           0.2 * (c / c252);
}

// ---------------------------------------------------------------------------
//  Market-regime table for the Pierpont tight-breakout strategies
//  (strategies/private.cpp). Check 5 of the article is QQQ closing
//  above its 50-day SMA — a series no stock universe contains (QQQ
//  sits in the ETF batch), so unlike the tables above this one is
//  not built from the loaded frames: main.cpp loads QQQ's adjusted
//  closes from ClickHouse (load_close_prices) and fills the table
//  whenever a pierpont_* strategy is selected or is the gate. The
//  table stays empty otherwise (the demo included), and the
//  market-checked variants emit no signals in that case; dates
//  before QQQ's 50th close (1999) are absent and fail the check.
// ---------------------------------------------------------------------------

// date -> QQQ closed above its 50-day SMA that day.
inline std::map<std::string, bool>& market_ok_table() {
    static std::map<std::string, bool> table;
    return table;
}

// True only when the table was built and `date` is in it with QQQ
// above its 50-day. Absent date (no table, pre-1999, a QQQ holiday
// the ticker traded through) fails the check.
inline bool market_ok(const std::string& date) {
    const auto& table = market_ok_table();
    const auto di = table.find(date);
    return di != table.end() && di->second;
}
}  // namespace xsec
