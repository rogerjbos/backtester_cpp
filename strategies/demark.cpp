// ============================================================================
//  strategies/demark.cpp — Tom DeMark strategies.
//  (Counterpart: none in the repo — ported 2026-11-16 from Rust sources
//  supplied by Roger; see demark.h.)
//
//  Conventions match the rest of the port: signals detected at bar i
//  are written to bar i + 1; the Rust reads its trigger bars with
//  .unwrap() and would panic on a null, while here a NaN simply fails
//  every comparison — the same observable behaviour on real data, whose
//  price query excludes null adjusted columns. buy[i] == 0 / sell[i] == 0
//  guards are kept exactly where the Rust has them (Sequential and
//  Combo have none). TDMA1/TDMA2 use tech::sma, as the Rust uses
//  technical::sma — including the nested smoothing in TDMA1, which
//  inherits tech::sma's NaN-skipping windows.
// ============================================================================

#include "demark.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>
#include <utility>

#include "technical.h"

// ---------------------------------------------------------------------------
//  td_absolute_retracement — unlike conventional Fibonacci retracements,
//  which take the *range* between a high and low, DeMark multiplies the
//  absolute price level itself by the Fib ratios:
//
//    support  off significant high H : 0.618 H, 0.500 H, 0.382 H, 0.236 H
//    resist.  off significant low  L : 1.382 L, 1.500 L, 1.618 L,
//                                      2.000 L, 2.236 L
//
//  Strict DeMark anchors H and L to all-time extremes and re-initialises
//  after a 138.2% counter-rally — that re-anchoring rule is NOT
//  implemented in the Rust, and not here either. The "significant"
//  high/low is the max/min over the last `param` bars (default 252).
//  DeMark flags this as a CONTEXT indicator best paired with TD
//  Sequential / Combo, so expect counter-trend / mean-reverting
//  behaviour with a modest standalone hit-rate.
//
//  Trigger:
//    buy  — bar's low pierces a support level for the first time (prior
//           bar was above it), close holds above the level, close > open.
//    sell — mirror against a resistance level.
// ---------------------------------------------------------------------------
BuySell td_absolute_retracement(const Frame& df, double param) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    const std::size_t lookback =
        param > 0.0 ? static_cast<std::size_t>(param) : 252;
    const std::size_t warmup = lookback + 1;
    if (len <= warmup) return out;

    static const double support_ratios[4] = {0.618, 0.500, 0.382, 0.236};
    static const double resist_ratios[5] = {1.382, 1.500, 1.618, 2.000,
                                             2.236};

    for (std::size_t i = warmup; i + 1 < len; ++i) {
        const double inf = std::numeric_limits<double>::infinity();
        double sig_high = -inf;
        double sig_low = inf;
        for (std::size_t k = i - lookback; k < i; ++k) {
            const double h = high[k];
            const double l = low[k];
            if (!std::isnan(h) && h > sig_high) sig_high = h;
            if (!std::isnan(l) && l < sig_low) sig_low = l;
        }
        if (std::isinf(sig_high) || std::isinf(sig_low) || sig_low <= 0.0) {
            continue;
        }

        const double l_i = low[i];
        const double h_i = high[i];
        const double c_i = close[i];
        const double o_i = open[i];
        const double l_prev = low[i - 1];
        const double h_prev = high[i - 1];

        // Support test: price corrected from sig_high to a Fib level
        // and reversed on the bar.
        for (double r : support_ratios) {
            const double level = sig_high * r;
            if (l_prev > level && l_i <= level && c_i > level &&
                c_i > o_i && out.buy[i] == 0) {
                out.buy[i + 1] = 1;
                break;
            }
        }

        // Resistance test (mirror).
        for (double r : resist_ratios) {
            const double level = sig_low * r;
            if (h_prev < level && h_i >= level && c_i < level &&
                c_i < o_i && out.sell[i] == 0) {
                out.sell[i + 1] = -1;
                break;
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  td_sequential — TD Sequential. Shares its SETUP phase with Combo:
//
//    SETUP (shared):
//      * buy setup  = 9 consecutive bars where close[i] < close[i-4]
//      * sell setup = 9 consecutive bars where close[i] > close[i-4]
//      * a non-strict bar resets the streak to 0.
//
//    SEQUENTIAL COUNTDOWN (begins on setup bar 9):
//      * buy:  count bars where close[i] < low[i-2]   (1..=13)
//      * sell: count bars where close[i] > high[i-2]
//      * bar-13 qualifier: low[13] < close[countdown_8] (buy) — the
//        count is held at 12 until a bar satisfies it. Mirror for sell
//        (high[13] > close[countdown_8]).
//
//    CANCELLATION: an opposite-direction setup-9 wipes the active
//    countdown. RECYCLE is not implemented in the Rust (a same-direction
//    streak hitting 17+ should restart the count from the latest 9) and
//    is not implemented here either.
// ---------------------------------------------------------------------------
BuySell td_sequential(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    const std::size_t warmup = 5;
    if (len <= warmup + 1) return out;

    std::size_t buy_setup = 0;
    std::size_t sell_setup = 0;
    bool buy_cd_active = false;
    bool sell_cd_active = false;
    std::size_t buy_cd = 0;
    std::size_t sell_cd = 0;
    double buy_cd_8_close = NAN_D;
    double sell_cd_8_close = NAN_D;

    for (std::size_t i = warmup; i + 1 < len; ++i) {
        const double c = close[i];
        const double c_4 = close[i - 4];
        const double l = low[i];
        const double h = high[i];
        const double l_2 = low[i - 2];
        const double h_2 = high[i - 2];

        if (c < c_4) {
            buy_setup += 1;
            sell_setup = 0;
        } else if (c > c_4) {
            sell_setup += 1;
            buy_setup = 0;
        } else {
            buy_setup = 0;
            sell_setup = 0;
        }

        if (buy_setup == 9) {
            sell_cd_active = false;
            sell_cd = 0;
            sell_cd_8_close = NAN_D;
            if (!buy_cd_active) {
                buy_cd_active = true;
                buy_cd = 0;
                buy_cd_8_close = NAN_D;
            }
        }
        if (sell_setup == 9) {
            buy_cd_active = false;
            buy_cd = 0;
            buy_cd_8_close = NAN_D;
            if (!sell_cd_active) {
                sell_cd_active = true;
                sell_cd = 0;
                sell_cd_8_close = NAN_D;
            }
        }

        if (buy_cd_active) {
            if (buy_cd < 12) {
                if (c < l_2) {
                    buy_cd += 1;
                    if (buy_cd == 8) buy_cd_8_close = c;
                }
            } else if (buy_cd == 12 && c < l_2 &&
                       !std::isnan(buy_cd_8_close) &&
                       l < buy_cd_8_close) {
                out.buy[i + 1] = 1;
                buy_cd_active = false;
                buy_cd = 0;
                buy_cd_8_close = NAN_D;
            }
        }

        if (sell_cd_active) {
            if (sell_cd < 12) {
                if (c > h_2) {
                    sell_cd += 1;
                    if (sell_cd == 8) sell_cd_8_close = c;
                }
            } else if (sell_cd == 12 && c > h_2 &&
                       !std::isnan(sell_cd_8_close) &&
                       h > sell_cd_8_close) {
                out.sell[i + 1] = -1;
                sell_cd_active = false;
                sell_cd = 0;
                sell_cd_8_close = NAN_D;
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  td_combo — TD Combo. Same SETUP as Sequential (see above). The
//  COUNTDOWN differs: it begins on setup bar 9 in this version (strict
//  DeMark counts from setup bar 1 — a documented simplification in the
//  Rust, kept here), and each countdown bar must satisfy all 4
//  conditions:
//    1. close < low[-2]  (buy)  /  close > high[-2]  (sell)
//    2. close < close[-1] (buy) /  close > close[-1] (sell)
//    3. close < prev_countdown_close (buy) / mirror for sell
//    4. low  < low[-1]   (buy)  /  high  > high[-1]  (sell)
//  13 such bars is the exhaustion signal. Cancellation as in
//  Sequential; recycle not implemented, as in the Rust.
// ---------------------------------------------------------------------------
BuySell td_combo(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    const std::size_t warmup = 5;
    if (len <= warmup + 1) return out;

    std::size_t buy_setup = 0;
    std::size_t sell_setup = 0;
    bool buy_cd_active = false;
    bool sell_cd_active = false;
    std::size_t buy_cd = 0;
    std::size_t sell_cd = 0;
    double prev_buy_cd_close = NAN_D;
    double prev_sell_cd_close = NAN_D;

    for (std::size_t i = warmup; i + 1 < len; ++i) {
        const double c = close[i];
        const double c_1 = close[i - 1];
        const double c_4 = close[i - 4];
        const double l = low[i];
        const double l_1 = low[i - 1];
        const double l_2 = low[i - 2];
        const double h = high[i];
        const double h_1 = high[i - 1];
        const double h_2 = high[i - 2];

        if (c < c_4) {
            buy_setup += 1;
            sell_setup = 0;
        } else if (c > c_4) {
            sell_setup += 1;
            buy_setup = 0;
        } else {
            buy_setup = 0;
            sell_setup = 0;
        }

        if (buy_setup == 9) {
            sell_cd_active = false;
            sell_cd = 0;
            prev_sell_cd_close = NAN_D;
            if (!buy_cd_active) {
                buy_cd_active = true;
                buy_cd = 0;
                prev_buy_cd_close = NAN_D;
            }
        }
        if (sell_setup == 9) {
            buy_cd_active = false;
            buy_cd = 0;
            prev_buy_cd_close = NAN_D;
            if (!sell_cd_active) {
                sell_cd_active = true;
                sell_cd = 0;
                prev_sell_cd_close = NAN_D;
            }
        }

        if (buy_cd_active && buy_cd < 13) {
            const bool cond1 = c < l_2;
            const bool cond2 = c < c_1;
            const bool cond3 = buy_cd == 0 || c < prev_buy_cd_close;
            const bool cond4 = l < l_1;
            if (cond1 && cond2 && cond3 && cond4) {
                buy_cd += 1;
                prev_buy_cd_close = c;
                if (buy_cd == 13) {
                    out.buy[i + 1] = 1;
                    buy_cd_active = false;
                    buy_cd = 0;
                    prev_buy_cd_close = NAN_D;
                }
            }
        }

        if (sell_cd_active && sell_cd < 13) {
            const bool cond1 = c > h_2;
            const bool cond2 = c > c_1;
            const bool cond3 = sell_cd == 0 || c > prev_sell_cd_close;
            const bool cond4 = h > h_1;
            if (cond1 && cond2 && cond3 && cond4) {
                sell_cd += 1;
                prev_sell_cd_close = c;
                if (sell_cd == 13) {
                    out.sell[i + 1] = -1;
                    sell_cd_active = false;
                    sell_cd = 0;
                    prev_sell_cd_close = NAN_D;
                }
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  td_lines — mechanical trend-line construction:
//    * TD point (Level N) — a high/low flanked by N strictly lower highs
//      (or higher lows) on each side. Confirmed N bars after the pivot.
//    * Supply line — line through the two most recent TD highs, only
//      valid if the more recent high is LOWER (descending line).
//    * Demand line — same on TD lows, ascending.
//
//  Trade trigger ("confirmed" breakout):
//    1. Crossing bar B closes through the projected line.
//    2. Qualifier — bar B-1 closed against the breakout direction (down
//       close before an upside break, up close before a downside break).
//    3. Confirmation at bar B+1 — open in the breakout direction past
//       close[B], extreme exceeds prior 3 bars' high/low, and close
//       continues in the breakout direction.
//
//  The signal flag is set on the bar AFTER confirmation, matching the
//  next-bar-execution convention used elsewhere in this codebase. The
//  TD-point lists keep only the 16 most recent points, as in the Rust.
// ---------------------------------------------------------------------------
BuySell td_lines(const Frame& df, double param) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    const std::size_t level =
        param > 0.0 ? static_cast<std::size_t>(param) : 1;
    const std::size_t warmup = 4 + level * 2;
    if (len <= warmup + 1) return out;

    std::deque<std::pair<std::size_t, double>> td_highs;
    std::deque<std::pair<std::size_t, double>> td_lows;

    for (std::size_t i = warmup; i + 1 < len; ++i) {
        // Confirm a TD point at bar k = i - level: it has `level`
        // strictly lower highs (or higher lows) before AND after.
        const std::size_t k = i - level;
        if (k >= level) {
            const double hk = high[k];
            const double lk = low[k];
            bool is_high = !std::isnan(hk);
            bool is_low = !std::isnan(lk);
            for (std::size_t l = 1; l <= level; ++l) {
                const double hb = high[k - l];
                const double ha = high[k + l];
                const double lb = low[k - l];
                const double la = low[k + l];
                if (std::isnan(hb) || std::isnan(ha) || hb >= hk ||
                    ha >= hk) {
                    is_high = false;
                }
                if (std::isnan(lb) || std::isnan(la) || lb <= lk ||
                    la <= lk) {
                    is_low = false;
                }
            }
            if (is_high) {
                td_highs.emplace_back(k, hk);
                if (td_highs.size() > 16) td_highs.pop_front();
            }
            if (is_low) {
                td_lows.emplace_back(k, lk);
                if (td_lows.size() > 16) td_lows.pop_front();
            }
        }

        // Bar i is the confirmation bar; bar b = i-1 is the breakout bar.
        const std::size_t b = i - 1;
        if (b < 2) continue;
        const double cl_b = close[b];
        const double cl_bp = close[b - 1];
        const double cl_bpp = close[b - 2];

        // Supply line — descending, upside breakout.
        if (td_highs.size() >= 2) {
            const auto [i1, y1] = td_highs[td_highs.size() - 2];
            const auto [i2, y2] = td_highs[td_highs.size() - 1];
            if (i2 > i1 && y2 < y1 && i2 + level <= b) {
                const double slope =
                    (y2 - y1) / static_cast<double>(i2 - i1);
                const double line_b =
                    y2 + slope * (static_cast<double>(b) -
                                  static_cast<double>(i2));
                const double line_bp =
                    y2 + slope * (static_cast<double>(b - 1) -
                                  static_cast<double>(i2));
                const bool fresh_cross = cl_bp <= line_bp && cl_b > line_b;
                const bool qualified = cl_bp < cl_bpp;
                const double max3hi =
                    std::max({high[b], high[b - 1], high[b - 2]});
                const bool confirmed = open[i] > cl_b && high[i] > max3hi &&
                                       close[i] > cl_b;
                if (fresh_cross && qualified && confirmed &&
                    out.buy[i] == 0) {
                    out.buy[i + 1] = 1;
                }
            }
        }

        // Demand line — ascending, downside breakout.
        if (td_lows.size() >= 2) {
            const auto [i1, y1] = td_lows[td_lows.size() - 2];
            const auto [i2, y2] = td_lows[td_lows.size() - 1];
            if (i2 > i1 && y2 > y1 && i2 + level <= b) {
                const double slope =
                    (y2 - y1) / static_cast<double>(i2 - i1);
                const double line_b =
                    y2 + slope * (static_cast<double>(b) -
                                  static_cast<double>(i2));
                const double line_bp =
                    y2 + slope * (static_cast<double>(b - 1) -
                                  static_cast<double>(i2));
                const bool fresh_cross = cl_bp >= line_bp && cl_b < line_b;
                const bool qualified = cl_bp > cl_bpp;
                const double min3lo =
                    std::min({low[b], low[b - 1], low[b - 2]});
                const bool confirmed = open[i] < cl_b && low[i] < min3lo &&
                                       close[i] < cl_b;
                if (fresh_cross && qualified && confirmed &&
                    out.sell[i] == 0) {
                    out.sell[i + 1] = -1;
                }
            }
        }
    }
    return out;
}
