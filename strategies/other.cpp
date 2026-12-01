// ============================================================================
//  strategies/other.cpp — strategies that fit no existing module.
//  (Counterpart: none in the repo — ported 2026-11-16 from standalone
//  Rust pastes supplied by Roger; see other.h.)
//
//  Conventions match the rest of the port: signals detected at bar i
//  are written to bar i + 1; NaN bars are skipped in window statistics
//  and fail comparisons elsewhere (the Rust reads trigger bars with
//  .unwrap(), the same observable behaviour on real data). The Oliver
//  and Floyd strategies use tech::sma, as the Rust uses
//  technical::sma — including for the nested stochastic smoothing in
//  sr_levels and trend_pullback, which inherits tech::sma's
//  NaN-skipping windows.
// ============================================================================

#include "other.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

#include "technical.h"

// ---------------------------------------------------------------------------
//  oliver_msa — Momentum Structural Analysis (J. Michael Oliver).
//
//  Rather than draw trend lines on price, plot price as a deviation
//  from a long-term moving average ("zero line") and look for trend
//  STRUCTURE on that momentum series. A bull trend builds rising
//  "pillars" (reaction lows stepping up) plus a flat horizontal
//  "shelf" of clustered recent lows. A trend does not break until
//  both the rising structure and the horizontal shelf are violated.
//  The mirror setup applies on the bear side.
//
//  `param` is the long-term moving-average lookback (0 -> 252).
//
//  Caveat, from the Rust: this is a coarse encoding — rolling min/max
//  instead of true pivot detection, and a single break threshold
//  instead of "convergent" P&F-style triple-bottom logic. The next
//  refinement would be (a) actual fractal pivot detection so the
//  "rising pillars" check is on confirmed reaction lows, and
//  (b) requiring >= 3 in-line pivot lows before arming the sell.
// ---------------------------------------------------------------------------
BuySell oliver_msa(const Frame& df, double param) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& close = df.close;

    const std::size_t lookback =
        param > 0.0 ? static_cast<std::size_t>(param) : 252;
    // Recent shelf window where we expect a flat cluster of extremes.
    const std::size_t shelf_len = std::max(lookback / 4, std::size_t{20});
    // Prior structure window: where the rising/falling pillars live.
    const std::size_t structure_len = std::max(lookback, shelf_len * 3);
    // Required gap between the prior structure extreme and the current
    // shelf extreme for the structure to qualify as "rising" (or
    // "falling"), in momentum units (fractions of the long-term mean).
    const double pillar_gap = 0.05;

    const std::size_t warmup = lookback + structure_len + 2;
    if (len <= warmup) return out;

    const auto ma = tech::sma(close, lookback);

    std::vector<double> m(len, NAN_D);
    for (std::size_t i = lookback; i < len; ++i) {
        const double a = ma[i];
        if (a > 0.0) m[i] = close[i] / a - 1.0;
    }

    const double inf = std::numeric_limits<double>::infinity();
    for (std::size_t i = warmup; i + 1 < len; ++i) {
        const double cur = m[i];
        const double prev = m[i - 1];
        if (std::isnan(cur) || std::isnan(prev)) continue;

        const std::size_t shelf_start = i - shelf_len;
        const std::size_t prior_start = i - structure_len;
        const std::size_t prior_end = shelf_start;

        double shelf_min = inf;
        double shelf_max = -inf;
        for (std::size_t k = shelf_start; k < i; ++k) {
            const double v = m[k];
            if (std::isnan(v)) continue;
            if (v < shelf_min) shelf_min = v;
            if (v > shelf_max) shelf_max = v;
        }
        double prior_min = inf;
        double prior_max = -inf;
        for (std::size_t k = prior_start; k < prior_end; ++k) {
            const double v = m[k];
            if (std::isnan(v)) continue;
            if (v < prior_min) prior_min = v;
            if (v > prior_max) prior_max = v;
        }
        if (std::isinf(shelf_min) || std::isinf(prior_min)) continue;

        // Bearish: rising pillars (prior_min well below shelf_min) AND
        // momentum breaks down through the recent shelf low.
        const bool rising_structure = shelf_min - prior_min >= pillar_gap;
        if (rising_structure && prev >= shelf_min && cur < shelf_min &&
            out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        }
        // Bullish: falling ceilings (prior_max well above shelf_max)
        // AND momentum breaks up through the recent shelf high.
        const bool falling_structure = prior_max - shelf_max >= pillar_gap;
        if (falling_structure && prev <= shelf_max && cur > shelf_max &&
            out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  oliver_aged_zero_cross — Momentum 102, "Return to the Mean
//  (revisited)". Trends that stay above the long-term zero line for an
//  "aged" stretch tend to overshoot the mean on the way back. Sell
//  when momentum finally crosses below zero after a sustained run
//  above; mirror buy after a sustained run below.
//
//  `param` is the aged-duration threshold in bars (0 -> 504). The
//  long-term lookback is fixed at 252. Note the run counters update
//  AFTER the cross check, so the run length is measured through the
//  bar before the cross; a bar at exactly zero counts toward the
//  "below" run, as in the Rust.
// ---------------------------------------------------------------------------
BuySell oliver_aged_zero_cross(const Frame& df, double param) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& close = df.close;

    const std::size_t aged_threshold =
        param > 0.0 ? static_cast<std::size_t>(param) : 504;
    const std::size_t lookback = 252;
    if (len <= lookback + 2) return out;

    const auto ma = tech::sma(close, lookback);

    std::vector<double> m(len, NAN_D);
    for (std::size_t i = lookback; i < len; ++i) {
        const double a = ma[i];
        if (a > 0.0) m[i] = close[i] / a - 1.0;
    }

    std::size_t run_above = 0;
    std::size_t run_below = 0;
    for (std::size_t i = lookback; i + 1 < len; ++i) {
        const double cur = m[i];
        const double prev = m[i - 1];
        if (std::isnan(cur) || std::isnan(prev)) continue;

        const bool crossed_down = prev > 0.0 && cur <= 0.0;
        const bool crossed_up = prev < 0.0 && cur >= 0.0;

        if (crossed_down && run_above >= aged_threshold &&
            out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        } else if (crossed_up && run_below >= aged_threshold &&
                   out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        }

        if (cur > 0.0) {
            run_above += 1;
            run_below = 0;
        } else {
            run_below += 1;
            run_above = 0;
        }
    }
    return out;
}

namespace {

// (broken below shelf -> sell side, broken above shelf -> buy side)
// for one momentum series at bar i: the same shelf / pillar logic as
// oliver_msa, without the previous-bar condition.
std::pair<bool, bool> oliver_broken(const std::vector<double>& m,
                                    std::size_t shelf_len,
                                    std::size_t structure_len,
                                    std::size_t i) {
    const double cur = m[i];
    if (std::isnan(cur) || i < structure_len) return {false, false};

    const std::size_t shelf_start = i - shelf_len;
    const std::size_t prior_start = i - structure_len;
    const std::size_t prior_end = shelf_start;

    const double inf = std::numeric_limits<double>::infinity();
    double shelf_min = inf;
    double shelf_max = -inf;
    for (std::size_t k = shelf_start; k < i; ++k) {
        const double v = m[k];
        if (std::isnan(v)) continue;
        if (v < shelf_min) shelf_min = v;
        if (v > shelf_max) shelf_max = v;
    }
    double prior_min = inf;
    double prior_max = -inf;
    for (std::size_t k = prior_start; k < prior_end; ++k) {
        const double v = m[k];
        if (std::isnan(v)) continue;
        if (v < prior_min) prior_min = v;
        if (v > prior_max) prior_max = v;
    }
    if (std::isinf(shelf_min) || std::isinf(prior_min)) {
        return {false, false};
    }

    const double pillar_gap = 0.05;
    const bool rising = shelf_min - prior_min >= pillar_gap;
    const bool falling = prior_max - shelf_max >= pillar_gap;
    return {rising && cur < shelf_min, falling && cur > shelf_max};
}

}  // namespace

// ---------------------------------------------------------------------------
//  oliver_dual_confirm — "MSA prefers to see both annual studies shift
//  trend before making assumptions." Require the structural break on
//  BOTH the 252-bar and the 756-bar momentum curves at the same bar.
//  Fires only on the bar where the second timeframe joins the first
//  (the rising edge of the joint condition). `param` is unused.
//  Warmup is 756 + 756 + 2 = 1514 bars — this can only ever fire on
//  long testing histories, never on a one-year production window.
// ---------------------------------------------------------------------------
BuySell oliver_dual_confirm(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& close = df.close;

    const std::size_t lb_short = 252;
    const std::size_t lb_long = 756;
    const std::size_t shelf_short = std::max(lb_short / 4, std::size_t{20});
    const std::size_t shelf_long = std::max(lb_long / 4, std::size_t{20});
    const std::size_t structure_short =
        std::max(lb_short, shelf_short * 3);
    const std::size_t structure_long = std::max(lb_long, shelf_long * 3);

    const std::size_t warmup = lb_long + structure_long + 2;
    if (len <= warmup) return out;

    const auto ma_short = tech::sma(close, lb_short);
    const auto ma_long = tech::sma(close, lb_long);

    std::vector<double> m_short(len, NAN_D);
    std::vector<double> m_long(len, NAN_D);
    for (std::size_t i = lb_short; i < len; ++i) {
        const double a = ma_short[i];
        if (a > 0.0) m_short[i] = close[i] / a - 1.0;
    }
    for (std::size_t i = lb_long; i < len; ++i) {
        const double a = ma_long[i];
        if (a > 0.0) m_long[i] = close[i] / a - 1.0;
    }

    bool prev_both_sell = false;
    bool prev_both_buy = false;
    for (std::size_t i = warmup; i + 1 < len; ++i) {
        const auto [s_sell, s_buy] =
            oliver_broken(m_short, shelf_short, structure_short, i);
        const auto [l_sell, l_buy] =
            oliver_broken(m_long, shelf_long, structure_long, i);

        const bool both_sell = s_sell && l_sell;
        const bool both_buy = s_buy && l_buy;

        // Fire only on the bar where the second timeframe joins.
        if (both_sell && !prev_both_sell && out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        }
        if (both_buy && !prev_both_buy && out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        }

        prev_both_sell = both_sell;
        prev_both_buy = both_buy;
    }
    return out;
}

// ---------------------------------------------------------------------------
//  break_retest — Dave Floyd "Break and Retest" (TTDF_05 scenarios 2
//  and 5). When price breaks an S/R level and then comes back to
//  retest it from the OTHER side without breaking back through, the
//  level has role-reversed. Floyd: "support is support until proven
//  otherwise"; once proven otherwise, fade the retest.
//
//    bullish (scenario 5): close crosses above the rolling-N-bar high,
//      then within `retest_window` bars price pulls back, low pierces
//      the broken level, close holds ABOVE -> buy.
//    bearish (scenario 2): mirror at the rolling low.
//
//  `param` is the channel lookback (0 -> 60); the retest window is
//  fixed at 20 bars. Distinct from sr_levels, which fires on
//  level-tests-that-hold without requiring a prior break.
// ---------------------------------------------------------------------------
BuySell break_retest(const Frame& df, double param) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    const std::size_t lookback =
        param > 0.0 ? static_cast<std::size_t>(param) : 60;
    const std::size_t retest_window = 20;
    const std::size_t warmup = lookback + 2;
    if (len <= warmup) return out;

    const double inf = std::numeric_limits<double>::infinity();
    std::optional<std::pair<std::size_t, double>> last_up_break;
    std::optional<std::pair<std::size_t, double>> last_dn_break;

    for (std::size_t i = warmup; i + 1 < len; ++i) {
        double hi_band = -inf;
        double lo_band = inf;
        for (std::size_t k = i - lookback; k < i; ++k) {
            const double h = high[k];
            const double l = low[k];
            if (!std::isnan(h) && h > hi_band) hi_band = h;
            if (!std::isnan(l) && l < lo_band) lo_band = l;
        }
        if (std::isinf(hi_band) || std::isinf(lo_band)) continue;

        const double cl = close[i];
        const double cl_prev = close[i - 1];
        const double l_i = low[i];
        const double h_i = high[i];

        if (cl_prev <= hi_band && cl > hi_band) {
            last_up_break = {i, hi_band};
        }
        if (cl_prev >= lo_band && cl < lo_band) {
            last_dn_break = {i, lo_band};
        }

        if (last_up_break.has_value()) {
            const auto [idx, level] = *last_up_break;
            if (i > idx) {
                if (i - idx > retest_window) {
                    last_up_break.reset();
                } else if (l_i <= level && cl > level &&
                           out.buy[i] == 0) {
                    out.buy[i + 1] = 1;
                    last_up_break.reset();
                }
            }
        }
        if (last_dn_break.has_value()) {
            const auto [idx, level] = *last_dn_break;
            if (i > idx) {
                if (i - idx > retest_window) {
                    last_dn_break.reset();
                } else if (h_i >= level && cl < level &&
                           out.sell[i] == 0) {
                    out.sell[i + 1] = -1;
                    last_dn_break.reset();
                }
            }
        }
    }
    return out;
}

namespace {

// Slow stochastic %K (lb, smooth): raw %K over the trailing window
// ending at (and including) bar i, smoothed with tech::sma. Shared by
// sr_levels and trend_pullback, whose Rust computes it identically.
std::vector<double> slow_stoch_k(const Frame& df, std::size_t lb,
                                 std::size_t smooth) {
    const std::size_t len = df.size();
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    const double inf = std::numeric_limits<double>::infinity();
    std::vector<double> raw_k(len, NAN_D);
    for (std::size_t i = lb - 1; i < len; ++i) {
        double hh = -inf;
        double ll = inf;
        for (std::size_t k = i + 1 - lb; k <= i; ++k) {
            const double h = high[k];
            const double l = low[k];
            if (!std::isnan(h) && h > hh) hh = h;
            if (!std::isnan(l) && l < ll) ll = l;
        }
        const double c = close[i];
        if (hh > ll) raw_k[i] = 100.0 * (c - ll) / (hh - ll);
    }
    return tech::sma(raw_k, smooth);
}

}  // namespace

// ---------------------------------------------------------------------------
//  sr_levels — Dave Floyd "Objective" Support/Resistance levels
//  (TTDF_04A + TTDF_04B).
//
//  CAVEAT, from the Rust: Floyd's actual level-calculation formula is
//  proprietary (Symbolik) and never disclosed. This is a best-effort
//  APPROXIMATION using a rolling-N-bar channel as the "objective"
//  level — Donchian-style — combined with the rest of his disclosed
//  stack: trend filter, stochastic filter, and his concession that
//  you can fade the trend at MAJOR (longer-timeframe) levels.
//
//  `param` is the channel lookback (0 -> 60). Floyd's colour tiers map
//  roughly to 20 (short-term), 60 (swing), 120 (medium-long), 252
//  (long-term). Counter-trend trades are only allowed at lookback
//  >= 120.
//
//  Trigger: bar's low pierces the rolling-min and close holds above
//  (buy); bar's high pierces the rolling-max and close holds below
//  (sell). Plus a 20-MA slope filter and stochastic 15,3 in the
//  neutral 20-80 zone turning back in the trade direction.
// ---------------------------------------------------------------------------
BuySell sr_levels(const Frame& df, double param) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    const std::size_t lookback =
        param > 0.0 ? static_cast<std::size_t>(param) : 60;
    const std::size_t ma_lb = 20;
    const std::size_t stoch_lb = 15;
    const std::size_t stoch_smooth = 3;
    const std::size_t slope_lb = 5;
    const std::size_t warmup =
        std::max({lookback, ma_lb, stoch_lb}) + stoch_smooth + slope_lb + 2;
    if (len <= warmup) return out;

    const auto ma = tech::sma(close, ma_lb);
    const auto stoch = slow_stoch_k(df, stoch_lb, stoch_smooth);

    const bool counter_trend_allowed = lookback >= 120;
    const double inf = std::numeric_limits<double>::infinity();

    for (std::size_t i = warmup; i + 1 < len; ++i) {
        // Rolling channel using bars BEFORE the current — fresh test.
        double hi_band = -inf;
        double lo_band = inf;
        for (std::size_t k = i - lookback; k < i; ++k) {
            const double h = high[k];
            const double l = low[k];
            if (!std::isnan(h) && h > hi_band) hi_band = h;
            if (!std::isnan(l) && l < lo_band) lo_band = l;
        }
        if (std::isinf(hi_band) || std::isinf(lo_band)) continue;

        const double cl = close[i];
        const double l_i = low[i];
        const double h_i = high[i];
        const double m = ma[i];
        const double m_back = ma[i - slope_lb];
        const double sk = stoch[i];
        const double sk_prev = stoch[i - 1];
        if (std::isnan(m) || std::isnan(m_back) || std::isnan(sk) ||
            std::isnan(sk_prev)) {
            continue;
        }

        const bool trend_up = m > m_back;
        const bool trend_dn = m < m_back;

        const bool support_test = l_i <= lo_band && cl > lo_band;
        const bool resist_test = h_i >= hi_band && cl < hi_band;

        if (support_test && sk >= 20.0 && sk <= 80.0 && sk > sk_prev &&
            (trend_up || counter_trend_allowed) && out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        }
        if (resist_test && sk >= 20.0 && sk <= 80.0 && sk < sk_prev &&
            (trend_dn || counter_trend_allowed) && out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}
