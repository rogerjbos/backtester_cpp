// ============================================================================
//  strategies/intraday.cpp — intraday v1 strategies (2026-12-07).
//  See intraday.h for the exact rules. Day boundaries come from the date
//  part of the Frame.date strings; nothing here assumes a bar count per
//  day beyond the opening range's first 6 bars.
// ============================================================================

#include "intraday.h"

#include <cmath>
#include <string>

#include "sample.h"  // ema()

namespace {

std::string day_of(const Frame& df, std::size_t i) { return df.date[i].substr(0, 10); }
std::string time_of(const Frame& df, std::size_t i) {
    return df.date[i].size() >= 16 ? df.date[i].substr(11, 5) : "";
}
bool bad(double x) { return std::isnan(x); }

}  // namespace

namespace {

// Opening-range breakout with a range of `range_bars` bars. Shared by the
// 30-minute (6 bars) and 15-minute (3 bars) variants, which differ only in
// the range length.
BuySell opening_range_breakout_n(const Frame& df, std::size_t range_bars) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    if (len < 8) return out;

    std::size_t i = 0;
    while (i < len) {
        // One day: [day_start, day_end).
        const std::size_t day_start = i;
        while (i < len && day_of(df, i) == day_of(df, day_start)) ++i;
        const std::size_t day_end = i;
        if (day_end - day_start < 8) continue;

        double orh = df.high[day_start], orl = df.low[day_start];
        const std::size_t range_end = std::min(day_start + range_bars, day_end);
        for (std::size_t j = day_start; j < range_end; ++j) {
            orh = std::max(orh, df.high[j]);
            orl = std::min(orl, df.low[j]);
        }
        (void)orl;  // the exit rule below uses the range high (see header)

        bool in_pos = false;
        for (std::size_t j = range_end; j + 1 < day_end; ++j) {
            const double c = df.close[j];
            if (bad(c)) continue;
            if (!in_pos && c > orh) {
                if (time_of(df, j) >= "15:25") break;  // no entries in the last 30 min
                out.buy[j + 1] = 1;
                in_pos = true;
            } else if (in_pos && c < orh) {
                out.sell[j + 1] = -1;
                in_pos = false;
            }
        }
    }
    return out;
}

}  // namespace

BuySell opening_range_breakout_30(const Frame& df, double /*param*/) {
    return opening_range_breakout_n(df, 6);  // first 6 bars = 30 minutes
}

BuySell opening_range_breakout_15(const Frame& df, double /*param*/) {
    return opening_range_breakout_n(df, 3);  // first 3 bars = 15 minutes
}

BuySell vwap_reversion(const Frame& df, double param) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    if (len < 3) return out;
    const double band = (param > 0.0 ? param : 0.5) / 100.0;

    double pv = 0.0, vol = 0.0, prev_ratio = 0.0;
    bool have_prev = false, in_pos = false;
    std::string cur_day;
    for (std::size_t i = 0; i < len; ++i) {
        if (day_of(df, i) != cur_day) {  // new day: reset session VWAP and state
            cur_day = day_of(df, i);
            pv = vol = 0.0;
            have_prev = false;
            in_pos = false;
        }
        const double tp = (df.high[i] + df.low[i] + df.close[i]) / 3.0;
        const double v = bad(df.volume[i]) ? 0.0 : df.volume[i];
        if (!bad(tp) && v > 0.0) { pv += tp * v; vol += v; }
        if (vol <= 0.0 || bad(df.close[i])) continue;
        const double vwap = pv / vol;
        const double ratio = df.close[i] / vwap;
        if (have_prev && i + 1 < len && day_of(df, i + 1) == cur_day) {
            if (!in_pos && prev_ratio >= 1.0 - band && ratio < 1.0 - band) {
                out.buy[i + 1] = 1;
                in_pos = true;
            } else if (in_pos && ratio >= 1.0) {
                out.sell[i + 1] = -1;
                in_pos = false;
            }
        }
        prev_ratio = ratio;
        have_prev = true;
    }
    return out;
}

BuySell ema_cross_9_21_5min(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    if (len < 25) return out;
    const std::vector<double> e9 = ema(df.close, 2.0, 9);
    const std::vector<double> e21 = ema(df.close, 2.0, 21);
    for (std::size_t i = 1; i + 1 < len; ++i) {
        if (bad(e9[i]) || bad(e21[i]) || bad(e9[i - 1]) || bad(e21[i - 1])) continue;
        if (e9[i] > e21[i] && e9[i - 1] <= e21[i - 1]) out.buy[i + 1] = 1;
        else if (e9[i] < e21[i] && e9[i - 1] >= e21[i - 1]) out.sell[i + 1] = -1;
    }
    return out;
}

// ---------------------------------------------------------------------------
// Published-support strategies (2026-12-08). Bar indices below are
// day-relative: bar 0 = 09:30, bar 5's close ends the first 30 minutes,
// bar 11's close ends the first hour, bar 12 = 10:30, bar 72 = 15:30,
// bar 77 = 15:55. See intraday.h for the full rule statements.
// ---------------------------------------------------------------------------

BuySell gao_intraday_momentum(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    std::size_t i = 0;
    while (i < len) {
        // One day: [day_start, day_end).
        const std::size_t day_start = i;
        while (i < len && day_of(df, i) == day_of(df, day_start)) ++i;
        const std::size_t day_end = i;
        // Need bar 5 (first-half-hour return) and bar 72 (entry).
        if (day_end - day_start < 73) continue;
        const double o0 = df.open[day_start], c5 = df.close[day_start + 5];
        if (bad(o0) || bad(c5) || o0 == 0.0) continue;
        const double r = c5 / o0 - 1.0;
        // Entry signal written to bar 72 itself: executes at the 15:30
        // open. r uses only bars 0..5, so there is no lookahead.
        if (r > 0.0) out.buy[day_start + 72] = 1;
        else if (r < 0.0) out.sell[day_start + 72] = -1;
        // No exit signal: --eod-flat closes the position at the close.
    }
    return out;
}

BuySell vwap_trend(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    if (len < 3) return out;

    // Session VWAP accumulated exactly as in vwap_reversion.
    double pv = 0.0, vol = 0.0, prev_ratio = 0.0;
    bool have_prev = false;
    std::string cur_day;
    for (std::size_t i = 0; i < len; ++i) {
        if (day_of(df, i) != cur_day) {  // new day: reset session VWAP
            cur_day = day_of(df, i);
            pv = vol = 0.0;
            have_prev = false;
        }
        const double tp = (df.high[i] + df.low[i] + df.close[i]) / 3.0;
        const double v = bad(df.volume[i]) ? 0.0 : df.volume[i];
        if (!bad(tp) && v > 0.0) { pv += tp * v; vol += v; }
        if (vol <= 0.0 || bad(df.close[i])) continue;
        const double vwap = pv / vol;
        const double ratio = df.close[i] / vwap;
        if (have_prev && i + 1 < len && day_of(df, i + 1) == cur_day) {
            // Crosses only: every cross emits, no position state is kept.
            if (prev_ratio <= 1.0 && ratio > 1.0) out.buy[i + 1] = 1;
            else if (prev_ratio >= 1.0 && ratio < 1.0) out.sell[i + 1] = -1;
        }
        prev_ratio = ratio;
        have_prev = true;
    }
    return out;
}

BuySell tod_first_hour_momentum(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    std::size_t i = 0;
    while (i < len) {
        // One day: [day_start, day_end).
        const std::size_t day_start = i;
        while (i < len && day_of(df, i) == day_of(df, day_start)) ++i;
        const std::size_t day_end = i;
        // Need bar 11 (direction) and bar 12 (entry).
        if (day_end - day_start < 13) continue;
        const double o0 = df.open[day_start], c11 = df.close[day_start + 11];
        if (bad(o0) || bad(c11) || o0 == 0.0) continue;
        const double r = c11 / o0 - 1.0;
        // Decided at the close of bar 11, written to bar 12 (10:30) per
        // the house convention; executes at that bar's open.
        if (r > 0.0) out.buy[day_start + 12] = 1;
        else if (r < 0.0) out.sell[day_start + 12] = -1;
        // No exit signal: held to the close via --eod-flat.
    }
    return out;
}

BuySell tod_last_half_hour_long(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    std::size_t i = 0;
    while (i < len) {
        // One day: [day_start, day_end).
        const std::size_t day_start = i;
        while (i < len && day_of(df, i) == day_of(df, day_start)) ++i;
        const std::size_t day_end = i;
        if (day_end - day_start < 73) continue;  // need bar 72 (15:30)
        // Unconditional: executes at the 15:30 open, closed by --eod-flat.
        out.buy[day_start + 72] = 1;
    }
    return out;
}
