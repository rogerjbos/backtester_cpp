// ============================================================================
//  strategies/bots.cpp — bot strategies.
//  (Counterpart of the Rust src/signals/bots.rs.)
// ============================================================================

#include "bots.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

#include "sample.h"
#include "technical.h"

// ---------------------------------------------------------------------------
//  TD Waldo 5 — fires when the close is flat versus the previous close
//  (relative move below tol); the direction of the prior move
//  (close[i-1] vs close[i-2]) decides the side, read as continuation or
//  reversal. param > 0 overrides the tolerance (default 0.0005 = 5 bps).
//
//  A bar with a missing close is skipped: in the Rust data path those
//  are polars nulls, which the Rust let-else pattern skips the same way.
// ---------------------------------------------------------------------------
static BuySell td_waldo_5_signals(const Frame& df, double param, bool continuation) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const double tol = param > 0.0 ? param : 0.0005;

    for (std::size_t i = 2; i + 1 < len; ++i) {
        const double cl = df.close[i];
        const double cl_1 = df.close[i - 1];
        const double cl_2 = df.close[i - 2];
        if (std::isnan(cl) || std::isnan(cl_1) || std::isnan(cl_2)) continue;
        if (cl_1 <= 0.0 || std::fabs(cl - cl_1) / cl_1 >= tol) continue;
        const bool prior_up = cl_1 > cl_2;
        const bool prior_down = cl_1 < cl_2;
        // Continuation: a pause after a rise is bullish, after a fall bearish.
        // Reversal: a pause after a fall is bullish (selling exhausted),
        // after a rise bearish.
        const bool bull = continuation ? prior_up : prior_down;
        const bool bear = continuation ? prior_down : prior_up;
        if (bull) out.buy[i + 1] = 1;
        else if (bear) out.sell[i + 1] = -1;
    }
    return out;
}

// TD Waldo 5, continuation form (per DeMark / LiteFinance description).
BuySell pattern_td_waldo_5(const Frame& df, double param) {
    return td_waldo_5_signals(df, param, true);
}

// ===========================================================================
//  The rest of bots.rs, ported 2026-11-16. These strategies draw on the
//  technical.rs helpers (namespace tech), as in the Rust file — unlike
//  contrarian_rsi_cross / contrarian_stochastic_cross above, which were
//  ported earlier from the sample.rs lineage at Roger's direction and
//  are left as they are. The "extremes" and "duration" strategies use
//  a signal-spacing idiom: a fresh signal requires the signal array to
//  be empty at bars i, i-1, i-2 (and i-3 in the 4-bar variants), which
//  no_signal() below checks.
// ===========================================================================

static bool no_signal(const std::vector<int>& v, std::size_t i, std::size_t n) {
    for (std::size_t k = 0; k < n; ++k) {
        if (v[i - k] != 0) return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
//  contrarian_aug_bbands — the close crosses back inside the augmented
//  Bollinger bands (20, 2.0, built from high/low): crossing down
//  through the lower band = buy, up through the upper = sell.
// ---------------------------------------------------------------------------
BuySell contrarian_aug_bbands(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& close = df.close;

    const std::size_t lookback = 20;
    const auto aug = tech::augmented_bollinger_bands(df.high, df.low, lookback, 2.0);
    const auto& upper = aug.first;
    const auto& lower = aug.second;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        if (cl < lower[i] && cl_1 > lower[i - 1]) {
            out.buy[i + 1] = 1;
        } else if (cl > upper[i] && cl_1 < upper[i - 1]) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  contrarian_bbands — the same crosses on the plain Bollinger(20, 2).
// ---------------------------------------------------------------------------
BuySell contrarian_bbands(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& close = df.close;

    const std::size_t lookback = 20;
    const auto bb = tech::bollinger_bands(close, lookback, 2.0);
    const auto& upper = bb.first;
    const auto& lower = bb.second;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        if (cl < lower[i] && cl_1 > lower[i - 1]) {
            out.buy[i + 1] = 1;
        } else if (cl > upper[i] && cl_1 < upper[i - 1]) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  contrarian_dual_bbands — the close must cross BOTH the augmented
//  and the plain bands on the same bar.
// ---------------------------------------------------------------------------
BuySell contrarian_dual_bbands(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& close = df.close;

    const std::size_t lookback = 20;
    const auto aug = tech::augmented_bollinger_bands(df.high, df.low, lookback, 2.0);
    const auto bb = tech::bollinger_bands(close, lookback, 2.0);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        if (cl < aug.second[i] && cl < bb.second[i] && cl_1 > aug.second[i - 1] &&
            cl_1 > bb.second[i - 1]) {
            out.buy[i + 1] = 1;
        } else if (cl > aug.first[i] && cl > bb.first[i] && cl_1 < aug.first[i - 1] &&
                   cl_1 < bb.first[i - 1]) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  contrarian_countdown_duration — extreme_duration of the countdown
//  indicator beyond +/-5: a downward run reaching -5 = buy, an upward
//  run reaching +5 = sell, with 3-bar signal spacing.
// ---------------------------------------------------------------------------
BuySell contrarian_countdown_duration(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t lookback = 8;
    const auto countdown = tech::countdown_indicator(df.open, df.high, df.low, df.close, 8, 3);
    const auto ed = tech::extreme_duration(countdown, 5.0, -5.0);
    const auto& downward = std::get<0>(ed);
    const auto& upward = std::get<1>(ed);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        if (downward[i] <= -5.0 && no_signal(out.buy, i, 3)) {
            out.buy[i + 1] = 1;
        } else if (upward[i] >= 5.0 && no_signal(out.sell, i, 3)) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  contrarian_countdown_extremes — the countdown indicator itself
//  beyond +/-10 (note: buy uses <=, sell uses >, as written), 4-bar
//  signal spacing.
// ---------------------------------------------------------------------------
BuySell contrarian_countdown_extremes(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t lookback = 8;
    const auto countdown = tech::countdown_indicator(df.open, df.high, df.low, df.close, 8, 3);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        if (countdown[i] <= -10.0 && no_signal(out.buy, i, 4)) {
            out.buy[i + 1] = 1;
        } else if (countdown[i] > 10.0 && no_signal(out.sell, i, 4)) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  k_extreme_duration — RSI(8) recovers through 35 after five bars
//  below it (and stays under 50), with the bar's low under the prior
//  bar's open = buy; mirror through 65 with the high under the prior
//  open (as written — the bearish side also uses <, not >) = sell.
// ---------------------------------------------------------------------------
BuySell k_extreme_duration(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    const double upper_barrier = 65.0;
    const double lower_barrier = 35.0;
    const std::size_t lookback = 8;
    const auto rsi = tech::rsi(close, lookback);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        const double cl = close[i];
        const double cl_2 = close[i - 2];
        const double op_1 = std::isnan(open[i - 1]) ? cl_2 : open[i - 1];
        const double hi = std::isnan(high[i]) ? cl : high[i];
        const double lo = std::isnan(low[i]) ? cl : low[i];

        if (lo < op_1 && rsi[i] < 50.0 && rsi[i] > lower_barrier && rsi[i - 1] < lower_barrier &&
            rsi[i - 2] < lower_barrier && rsi[i - 3] < lower_barrier &&
            rsi[i - 4] < lower_barrier && rsi[i - 5] < lower_barrier) {
            out.buy[i + 1] = 1;
        } else if (hi < op_1 && rsi[i] > 50.0 && rsi[i] < upper_barrier &&
                   rsi[i - 1] > upper_barrier && rsi[i - 2] > upper_barrier &&
                   rsi[i - 3] > upper_barrier && rsi[i - 4] > upper_barrier &&
                   rsi[i - 5] > upper_barrier) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  contrarian_demarker_extremes — DeMarker(14) at/beyond 0.30 / 0.70,
//  4-bar signal spacing.
// ---------------------------------------------------------------------------
BuySell contrarian_demarker_extremes(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t lookback = 14;
    const auto demark = tech::demarker(df.high, df.low, lookback);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        if (demark[i] <= 0.30 && no_signal(out.buy, i, 4)) {
            out.buy[i + 1] = 1;
        } else if (demark[i] >= 0.70 && no_signal(out.sell, i, 4)) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  contrarian_disparity_extremes — disparity index(14) at/beyond
//  -/+0.2, 4-bar signal spacing. (tech::disparity_index is in percent,
//  so these barriers are tight; as written in the Rust original.)
// ---------------------------------------------------------------------------
BuySell contrarian_disparity_extremes(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t lookback = 14;
    const auto disparity = tech::disparity_index(df.close, lookback);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        if (disparity[i] <= -0.2 && no_signal(out.buy, i, 4)) {
            out.buy[i + 1] = 1;
        } else if (disparity[i] >= 0.2 && no_signal(out.sell, i, 4)) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  contrarian_fisher_duration — extreme_duration of the Fisher
//  transform(14) beyond +/-1: downward run reaching -5 = buy, upward
//  reaching +5 = sell, 3-bar signal spacing.
// ---------------------------------------------------------------------------
BuySell contrarian_fisher_duration(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t lookback = 14;
    const auto fisher = tech::fisher_transform(df.high, df.low, df.close, 14);
    const auto ed = tech::extreme_duration(fisher, 1.0, -1.0);
    const auto& downward = std::get<0>(ed);
    const auto& upward = std::get<1>(ed);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        if (downward[i] <= -5.0 && no_signal(out.buy, i, 3)) {
            out.buy[i + 1] = 1;
        } else if (upward[i] >= 5.0 && no_signal(out.sell, i, 3)) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  contrarian_fisher_extremes — Fisher transform(14) at/beyond -/+2,
//  4-bar signal spacing.
// ---------------------------------------------------------------------------
BuySell contrarian_fisher_extremes(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t lookback = 14;
    const auto fisher = tech::fisher_transform(df.high, df.low, df.close, 14);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        if (fisher[i] <= -2.0 && no_signal(out.buy, i, 4)) {
            out.buy[i + 1] = 1;
        } else if (fisher[i] >= 2.0 && no_signal(out.sell, i, 4)) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  contrarian_real_range_extremes — the "real range index"
//  (low[i] - open[i-1]) / (high[i-1] - low[i-1]) at/beyond -/+2,
//  4-bar signal spacing. Reads the raw series, as written.
// ---------------------------------------------------------------------------
BuySell contrarian_real_range_extremes(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 3) continue;
        const double rri = (low[i] - open[i - 1]) / (high[i - 1] - low[i - 1]);
        if (rri <= -2.0 && no_signal(out.buy, i, 4)) {
            out.buy[i + 1] = 1;
        } else if (rri >= 2.0 && no_signal(out.sell, i, 4)) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  Divergence search shared by the RSI and stochastic versions: from
//  a bar i beyond a barrier, step forward (each nested loop breaks on
//  its first non-matching bar, exactly as in the Rust code) looking
//  for the indicator to leave the zone, return with a higher low (or
//  lower high) while price makes a lower low (or higher high), then
//  leave the zone again — the signal lands on the bar after that.
//  Note the bearish second-trough check also uses the LOWER barrier,
//  as written in both Rust versions.
// ---------------------------------------------------------------------------
static BuySell divergences_impl(const std::vector<double>& ind,
                                const std::vector<double>& close, double upper,
                                double lower, std::size_t lookback) {
    const std::size_t len = ind.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const std::size_t width = 20;
    if (len <= 2 * width + 1) return out;
    const std::size_t last = len - 2 * width - 1;

    for (std::size_t i = 0; i < last; ++i) {
        if (i < lookback) continue;
        if (ind[i] < lower) {
            for (std::size_t a = i + 1; a < i + width; ++a) {
                if (ind[a] > lower) {
                    const std::size_t last_a = std::min(len - 1, a + width);
                    for (std::size_t r = a + 1; r < last_a; ++r) {
                        if (ind[r] < lower && ind[r] > ind[i] && close[r] < close[i]) {
                            const std::size_t last_r = std::min(len - 1, r + width);
                            for (std::size_t s = r + 1; s < last_r; ++s) {
                                if (ind[s] > lower) {
                                    out.buy[s + 1] = 1;
                                    break;
                                } else {
                                    break;
                                }
                            }
                        } else {
                            break;
                        }
                    }
                } else {
                    break;
                }
            }
        }
        if (ind[i] > upper) {
            for (std::size_t a = i + 1; a < i + width; ++a) {
                if (ind[a] < upper) {
                    const std::size_t last_a = std::min(len - 1, a + width);
                    for (std::size_t r = a + 1; r < last_a; ++r) {
                        if (ind[r] > upper && ind[r] < ind[i] && close[r] > close[i]) {
                            const std::size_t last_r = std::min(len - 1, r + width);
                            for (std::size_t s = r + 1; s < last_r; ++s) {
                                if (ind[s] > lower) {
                                    out.sell[s + 1] = -1;
                                    break;
                                } else {
                                    break;
                                }
                            }
                        } else {
                            break;
                        }
                    }
                } else {
                    break;
                }
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  contrarian_rsi_divergences — divergences_impl on RSI(14), barriers
//  75 / 25.
// ---------------------------------------------------------------------------
BuySell contrarian_rsi_divergences(const Frame& df, double /*param*/) {
    const auto rsi = tech::rsi(df.close, 14);
    return divergences_impl(rsi, df.close, 75.0, 25.0, 14);
}

// ---------------------------------------------------------------------------
//  contrarian_rsi_duration — extreme_duration of RSI(14) beyond
//  70 / 30: downward run reaching -5 = buy, upward +5 = sell, 3-bar
//  signal spacing.
// ---------------------------------------------------------------------------
BuySell contrarian_rsi_duration(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t lookback = 14;
    const auto rsi = tech::rsi(df.close, lookback);
    const auto ed = tech::extreme_duration(rsi, 70.0, 30.0);
    const auto& downward = std::get<0>(ed);
    const auto& upward = std::get<1>(ed);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        if (downward[i] <= -5.0 && no_signal(out.buy, i, 3)) {
            out.buy[i + 1] = 1;
        } else if (upward[i] >= 5.0 && no_signal(out.sell, i, 3)) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  contrarian_rsi_extremes — RSI(14) at/below 25 / at/above 75, 4-bar
//  signal spacing.
// ---------------------------------------------------------------------------
BuySell contrarian_rsi_extremes(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t lookback = 14;
    const auto rsi = tech::rsi(df.close, lookback);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        if (rsi[i] <= 25.0 && no_signal(out.buy, i, 4)) {
            out.buy[i + 1] = 1;
        } else if (rsi[i] >= 75.0 && no_signal(out.sell, i, 4)) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  The inline stochastic shared by the stochastic_* strategies below:
//  raw %K on a 0-1 scale over bars i-13..i, 0 before the first window
//  — the same series contrarian_stochastic_cross uses. Window min/max
//  skip missing bars (polars semantics).
//
//  BUG FIXED (all three stochastic_* strategies below): the Rust code
//  pairs this 0-1 series with the RSI versions' 0-100 barriers
//  (75/25 and 80/20). On a 0-1 series the buy barriers pass vacuously
//  (every value is <= 25) and the sell barriers can never pass (no
//  value reaches 75), so the extremes version buys on a spacing
//  schedule regardless of the indicator and nothing ever sells. The
//  barriers below are scaled to the series: 75/25 -> 0.75/0.25 and
//  80/20 -> 0.80/0.20. The duration thresholds (+/-5) are run lengths,
//  not levels, and are unchanged.
// ---------------------------------------------------------------------------
static std::vector<double> bots_stochastic(const Frame& df) {
    const std::size_t len = df.size();
    std::vector<double> stoch(len, 0.0);
    const std::size_t lookback = 14;
    for (std::size_t i = lookback; i < len; ++i) {
        double min_val = NAN_D, max_val = NAN_D;
        for (std::size_t k = i - lookback + 1; k <= i; ++k) {
            if (!std::isnan(df.low[k])) min_val = std::isnan(min_val) ? df.low[k] : std::min(min_val, df.low[k]);
            if (!std::isnan(df.high[k])) max_val = std::isnan(max_val) ? df.high[k] : std::max(max_val, df.high[k]);
        }
        stoch[i] = (df.close[i] - min_val) / (max_val - min_val);
    }
    return stoch;
}

BuySell contrarian_stochastic_divergences(const Frame& df, double /*param*/) {
    const auto stoch = bots_stochastic(df);
    return divergences_impl(stoch, df.close, 0.75, 0.25, 14);
}

BuySell contrarian_stochastic_duration(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t lookback = 14;
    const auto stoch = bots_stochastic(df);
    const auto ed = tech::extreme_duration(stoch, 0.80, 0.20);
    const auto& downward = std::get<0>(ed);
    const auto& upward = std::get<1>(ed);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        if (downward[i] <= -5.0 && no_signal(out.buy, i, 3)) {
            out.buy[i + 1] = 1;
        } else if (upward[i] >= 5.0 && no_signal(out.sell, i, 3)) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

BuySell contrarian_stochastic_extremes(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t lookback = 14;
    const auto stoch = bots_stochastic(df);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        if (stoch[i] <= 0.25 && no_signal(out.buy, i, 4)) {
            out.buy[i + 1] = 1;
        } else if (stoch[i] >= 0.75 && no_signal(out.sell, i, 4)) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  contrarian_time_up_extremes — time_up(14) at/beyond -/+5, 4-bar
//  signal spacing.
// ---------------------------------------------------------------------------
BuySell contrarian_time_up_extremes(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t lookback = 14;
    const auto time = tech::time_up(df.close, lookback);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        if (time[i] <= -5.0 && no_signal(out.buy, i, 4)) {
            out.buy[i + 1] = 1;
        } else if (time[i] >= 5.0 && no_signal(out.sell, i, 4)) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  contrarian_tsabm — time spent above/below mean(34) at/beyond
//  -/+34, 4-bar signal spacing.
// ---------------------------------------------------------------------------
BuySell contrarian_tsabm(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t lookback = 34;
    const auto tsabm = tech::time_spent_above_below_mean(df.close, 34);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        if (tsabm[i] <= -34.0 && no_signal(out.buy, i, 4)) {
            out.buy[i + 1] = 1;
        } else if (tsabm[i] >= 34.0 && no_signal(out.sell, i, 4)) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  pattern_differentials — two falling closes with the "true low"
//  distance (prior close minus the lower of low / prior close)
//  widening while the "true high" distance narrows = buy; mirror =
//  sell. The true_* values are distances despite the names, as
//  written. Reads the raw series.
// ---------------------------------------------------------------------------
BuySell pattern_differentials(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& close = df.close;
    const auto& high = df.high;
    const auto& low = df.low;

    std::vector<double> true_low(len, 0.0), true_high(len, 0.0);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 2) continue;
        true_low[i] = close[i - 1] - std::min(low[i], close[i - 1]);
        true_high[i] = close[i - 1] - std::max(high[i], close[i - 1]);

        if (close[i] < close[i - 1] && close[i - 1] < close[i - 2] &&
            true_low[i] > true_low[i - 1] && true_high[i] < true_high[i - 1]) {
            out.buy[i + 1] = 1;
        } else if (close[i] > close[i - 1] && close[i - 1] > close[i - 2] &&
                   true_low[i] < true_low[i - 1] && true_high[i] > true_high[i - 1]) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  pattern_engulfing — an outside bar whose body engulfs the prior
//  bar's body, with an absolute 0.0005 body minimum.
//
//  BUG FIXED: the Rust bearish branch tests (cl - op) >= body with
//  cl < op, so the left side is negative and the branch is dead (the
//  same copy-paste shape as mfpr's tower). The bearish body below is
//  (op - cl), mirroring the bullish (cl - op).
// ---------------------------------------------------------------------------
BuySell pattern_engulfing(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    const double body = 0.0005;
    auto val_or = [](double v, double fb) { return std::isnan(v) ? fb : v; };

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 21) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double hi = val_or(high[i], cl);
        const double hi_1 = val_or(high[i - 1], cl_1);
        const double lo = val_or(low[i], cl);
        const double lo_1 = val_or(low[i - 1], cl_1);

        if (cl > op && cl_1 < op_1 && (cl - op) >= body && hi > hi_1 && lo < lo_1 &&
            cl > op_1 && op < cl_1) {
            out.buy[i + 1] = 1;
        } else if (cl < op && cl_1 > op_1 && (op - cl) >= body && hi < hi_1 && lo > lo_1 &&
                   cl < op_1 && op > cl_1) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  pattern_fibonacci_timing — the fibonacci_timing_pattern helper
//  (count 8, steps 5/3/2) reaching -8 on its buy series = buy, +8 on
//  its sell series = sell.
// ---------------------------------------------------------------------------
BuySell pattern_fibonacci_timing(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const double count = 8.0;
    const auto ftp = tech::fibonacci_timing_pattern(df.close, count, 5, 3, 2);
    const auto& ftp_buy = ftp.first;
    const auto& ftp_sell = ftp.second;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 5) continue;
        if (ftp_buy[i] == -count) {
            out.buy[i + 1] = 1;
        } else if (ftp_sell[i] == count) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  pattern_hammer — a tiny body (under 0.0004, absolute) with one long
//  wick (over 2x) and the other wick tiny: long lower wick = hammer
//  (buy), long upper wick = shooting star (sell).
// ---------------------------------------------------------------------------
BuySell pattern_hammer(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    const double body = 0.0004;
    const double wick = body * 2.0;
    const double same = body;
    auto val_or = [](double v, double fb) { return std::isnan(v) ? fb : v; };

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 1) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double op = val_or(open[i], cl_1);
        const double hi = val_or(high[i], cl);
        const double lo = val_or(low[i], cl);

        if (std::fabs(cl - op) < body && std::fabs(lo - op) > wick &&
            (std::fabs(hi - op) < same || std::fabs(hi - cl) < same)) {
            out.buy[i + 1] = 1;
        } else if (std::fabs(cl - op) < body && std::fabs(hi - op) > wick &&
                   (std::fabs(lo - op) < same || std::fabs(lo - cl) < same)) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  pattern_marubozu — a full-body bar with both wicks under 0.00025
//  (absolute).
//
//  BUG FIXED: the Rust bearish branch repeats the bullish wick pair —
//  (hi - cl) and (lo - op) — which for a down bar requires the close
//  to sit within 0.00025 of the high while also closing below the
//  open: dead for any real body. The bearish wicks below are the
//  mirror pair, (hi - op) and (lo - cl), as in mfpr's marubozu.
// ---------------------------------------------------------------------------
BuySell pattern_marubozu(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    const double body = 0.0005;
    const double same = body / 2.0;
    auto val_or = [](double v, double fb) { return std::isnan(v) ? fb : v; };

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 1) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double op = val_or(open[i], cl_1);
        const double hi = val_or(high[i], cl);
        const double lo = val_or(low[i], cl);

        if (cl > op && std::fabs(hi - cl) < same && std::fabs(lo - op) < same) {
            out.buy[i + 1] = 1;
        } else if (cl < op && std::fabs(hi - op) < same && std::fabs(lo - cl) < same) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  pattern_piercing — the bots flavour of piercing (a different, more
//  scrambled condition set than mfpr's piercing; ported as written).
// ---------------------------------------------------------------------------
BuySell pattern_piercing(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    const double body = 0.0005;
    auto val_or = [](double v, double fb) { return std::isnan(v) ? fb : v; };

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 2) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double hi = val_or(high[i], cl);
        const double hi_1 = val_or(high[i - 1], cl_1);
        const double lo = val_or(low[i], cl);
        const double lo_1 = val_or(low[i - 1], cl_1);

        if (cl_1 > op && op_1 > cl && cl_1 < cl && hi_1 > hi && lo_1 > lo && cl_1 < op_1 &&
            cl > op && cl - op > body) {
            out.buy[i + 1] = 1;
        } else if (cl_1 < op && op_1 < cl && cl_1 > cl && hi_1 < hi && lo_1 < lo &&
                   cl_1 > op_1 && cl < op && op - cl > body) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  pattern_td_camouflage — two passes, as written: "true" extremes
//  compare each bar with the bar TWO back (min of the two lows, max
//  of the two highs); the signal pass then tests the current bar
//  against the true extreme from two bars back. Bars whose true
//  extreme was never computed stay NaN and fail the comparisons.
// ---------------------------------------------------------------------------
BuySell pattern_td_camouflage(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    auto val_or = [](double v, double fb) { return std::isnan(v) ? fb : v; };
    std::vector<double> true_low(len, NAN_D), true_high(len, NAN_D);

    for (std::size_t i = 2; i < len; ++i) {
        const double cl = close[i];
        const double cl_2 = close[i - 2];
        const double hi = val_or(high[i], cl);
        const double hi_2 = val_or(high[i - 2], cl_2);
        const double lo = val_or(low[i], cl);
        const double lo_2 = val_or(low[i - 2], cl_2);
        true_low[i] = std::min(lo, lo_2);
        true_high[i] = std::max(hi, hi_2);
    }

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 2) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double op = val_or(open[i], cl_1);
        const double hi = val_or(high[i], cl);
        const double lo = val_or(low[i], cl);

        if (cl < cl_1 && cl > op && lo < true_low[i - 2]) {
            out.buy[i + 1] = 1;
        } else if (cl > cl_1 && cl < op && hi > true_high[i - 2]) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  pattern_td_clopwin — an inside bar (higher low, lower high) whose
//  close breaks the close of two bars back, either way.
// ---------------------------------------------------------------------------
BuySell pattern_td_clopwin(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    auto val_or = [](double v, double fb) { return std::isnan(v) ? fb : v; };

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 2) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double hi = val_or(high[i], cl);
        const double hi_1 = val_or(high[i - 1], cl_1);
        const double lo = val_or(low[i], cl);
        const double lo_1 = val_or(low[i - 1], cl_1);

        if (hi < hi_1 && lo > lo_1 && cl > cl_2) {
            out.buy[i + 1] = 1;
        } else if (hi < hi_1 && lo > lo_1 && cl < cl_2) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  pattern_td_trap — bar 1 is inside bar 2 (higher low, lower high);
//  the close breaks bar 1's high (buy) or low (sell).
// ---------------------------------------------------------------------------
BuySell pattern_td_trap(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    auto val_or = [](double v, double fb) { return std::isnan(v) ? fb : v; };

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 2) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double hi_1 = val_or(high[i - 1], cl_1);
        const double hi_2 = val_or(high[i - 2], cl_2);
        const double lo_1 = val_or(low[i - 1], cl_1);
        const double lo_2 = val_or(low[i - 2], cl_2);

        if (hi_1 < hi_2 && lo_1 > lo_2 && cl > hi_1) {
            out.buy[i + 1] = 1;
        } else if (hi_1 < hi_2 && lo_1 > lo_2 && cl < lo_1) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  pattern_td_waldo_5_rev — TD Waldo 5, reversal reading: the shared
//  helper with continuation = false. (In bots.rs but not registered
//  in strategy_config.rs.)
// ---------------------------------------------------------------------------
BuySell pattern_td_waldo_5_rev(const Frame& df, double param) {
    return td_waldo_5_signals(df, param, false);
}

// ---------------------------------------------------------------------------
//  pattern_td_waldo_6 — bar i-1 makes an 8-bar extreme low (or high)
//  with a wider close-to-extreme distance than the bar before it, and
//  bar i confirms by not extending the extreme. Windows with any
//  missing value are skipped, as in the Rust version.
// ---------------------------------------------------------------------------
BuySell pattern_td_waldo_6(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    for (std::size_t i = 9; i + 1 < len; ++i) {
        double hi[10], lo[10], cl[10];
        bool ok = true;
        for (std::size_t k = 0; k <= 9; ++k) {
            hi[k] = high[i - k];
            lo[k] = low[i - k];
            cl[k] = close[i - k];
            if (std::isnan(hi[k]) || std::isnan(lo[k]) || std::isnan(cl[k])) ok = false;
        }
        if (!ok) continue;
        bool new_low = true, new_high = true;
        for (std::size_t k = 2; k <= 9; ++k) {
            if (!(lo[1] < lo[k])) new_low = false;
            if (!(hi[1] > hi[k])) new_high = false;
        }
        if (new_low && (cl[1] - lo[1]) > (cl[2] - lo[2]) && lo[0] >= lo[1]) {
            out.buy[i + 1] = 1;
        } else if (new_high && (hi[1] - cl[1]) > (hi[2] - cl[2]) && hi[0] <= hi[1]) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  pattern_td_waldo_8 — the close clears all 7 prior highs (or lows)
//  but stays inside the 11-bar extreme, with the prior close stepping
//  the other way: a top (sell) or bottom (buy). Windows with any
//  missing value are skipped, as in the Rust version.
// ---------------------------------------------------------------------------
BuySell pattern_td_waldo_8(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    for (std::size_t i = 11; i + 1 < len; ++i) {
        double hi[12], lo[12], cl[12];
        bool ok = true;
        for (std::size_t k = 0; k <= 11; ++k) {
            hi[k] = high[i - k];
            lo[k] = low[i - k];
            cl[k] = close[i - k];
            if (std::isnan(hi[k]) || std::isnan(lo[k]) || std::isnan(cl[k])) ok = false;
        }
        if (!ok) continue;
        double max_hi_11 = hi[1], min_lo_11 = lo[1];
        for (std::size_t k = 2; k <= 11; ++k) {
            max_hi_11 = std::max(max_hi_11, hi[k]);
            min_lo_11 = std::min(min_lo_11, lo[k]);
        }
        bool above_all = true, below_all = true;
        for (std::size_t k = 1; k <= 7; ++k) {
            if (!(cl[0] < lo[k])) below_all = false;
            if (!(cl[0] > hi[k])) above_all = false;
        }
        if (below_all && cl[0] > min_lo_11 && cl[1] > cl[6]) {
            out.buy[i + 1] = 1;
        } else if (above_all && cl[0] < max_hi_11 && cl[1] < cl[6]) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  pattern_three_methods — the bots flavour: a falling window of
//  rising small bars reversed by a big down bar (buy form), mirror =
//  sell, over a 5-bar window with an absolute 0.0005 body minimum.
//
//  BUG FIXED: the Rust bearish branch tests (op - cl) > body with
//  cl > op — negative, so the branch is dead (same copy-paste shape
//  as pattern_engulfing above). The bearish body below is (cl - op).
// ---------------------------------------------------------------------------
BuySell pattern_three_methods(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& low = df.low;
    const auto& close = df.close;

    const double body = 0.0005;
    const std::size_t window = 5;
    auto val_or = [](double v, double fb) { return std::isnan(v) ? fb : v; };

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < window) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double cl_4 = close[i - 4];
        const double cl_window = close[i - window];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);
        const double op_3 = val_or(open[i - 3], cl_4);
        const double lo_3 = val_or(low[i - 3], cl_3);

        if (cl < op && cl < lo_3 && (op - cl) > body && cl_1 > op_1 && cl_1 > cl_2 &&
            cl_2 > op_2 && cl_2 > cl_3 && cl_1 > op_3 && cl_3 > cl_4 && cl_3 < cl_window) {
            out.buy[i + 1] = 1;
        } else if (cl > op && cl > lo_3 && (cl - op) > body && cl_1 < op_1 && cl_1 < cl_2 &&
                   cl_2 < op_2 && cl_2 < cl_3 && cl_1 < op_3 && cl_3 < cl_4 &&
                   cl_3 > cl_window) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  pattern_td_waldo_2 — two-bar pattern (DeMark / LiteFinance): bar
//  i-1 closes beyond the four closes before it, then bar i pulls back
//  but holds above (buy) / below (sell) the close before the pivot.
//  Bars with any missing close in the window are skipped, as in the
//  Rust version (which collects Option values). The Rust unit tests
//  for this function are mirrored in the port's test harness.
// ---------------------------------------------------------------------------
BuySell pattern_td_waldo_2(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& close = df.close;

    for (std::size_t i = 5; i + 1 < len; ++i) {
        double cl[6];
        bool ok = true;
        for (std::size_t k = 0; k <= 5; ++k) {
            cl[k] = close[i - k];
            if (std::isnan(cl[k])) ok = false;
        }
        if (!ok) continue;
        bool pivot_up = true, pivot_down = true;
        for (std::size_t k = 2; k <= 5; ++k) {
            if (!(cl[1] > cl[k])) pivot_up = false;
            if (!(cl[1] < cl[k])) pivot_down = false;
        }
        if (pivot_up && cl[0] < cl[1] && cl[0] > cl[2]) {
            out.buy[i + 1] = 1;
        } else if (pivot_down && cl[0] > cl[1] && cl[0] < cl[2]) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  pattern_three_line_strike — three rising closes off a bullish bar
//  3 back, then a bar that opens above the run and closes back under
//  bar 3's high (buy form); mirror = sell. (The duplicated cl_2 vs
//  cl_3 check in the Rust code is written once here.)
// ---------------------------------------------------------------------------
BuySell pattern_three_line_strike(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& close = df.close;

    auto val_or = [](double v, double fb) { return std::isnan(v) ? fb : v; };

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 4) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double cl_4 = close[i - 4];
        const double op_3 = val_or(open[i - 3], cl_4);
        const double hi = val_or(high[i], cl);
        const double hi_3 = val_or(high[i - 3], cl_3);

        if (cl_3 > op_3 && cl_2 > cl_3 && cl_1 > cl_2 && cl < hi_3 && hi > cl_1) {
            out.buy[i + 1] = 1;
        } else if (cl_3 < op_3 && cl_2 < cl_3 && cl_1 < cl_2 && cl > hi_3 && hi < cl_1) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}
