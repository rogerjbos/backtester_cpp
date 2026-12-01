// ============================================================================
//  strategies/mfpr.cpp — MFPR (candlestick pattern) strategies.
//  (Counterpart of the Rust src/signals/mfpr.rs.)
//
//  First batch ported 2026-11-15: barrier, tweezers, mirror, marubozu,
//  contrarian_doji_rsi, trend_fol_marubozu_k_vol_bands, star, hammer.
//  All are pure OHLC pattern loops except contrarian_doji_rsi (RSI) and
//  trend_fol_marubozu_k_vol_bands (K volatility band), which draw on
//  technical.rs — so the RSI here is tech::rsi, the technical.rs
//  lineage, matching the file's other helpers (k_volatility_band is
//  technical-only). Signals detected at bar i are written to bar i + 1,
//  as in the Rust versions.
//
//  Conventions, as elsewhere in this port:
//   - A missing (NaN) open falls back to the previous close and a
//     missing high/low to the bar's close — the Rust .unwrap_or(...)
//     defaults. Values the Rust code unwraps outright (closes, and
//     highs/lows in a few conditions) are read directly: a NaN makes
//     the comparisons fail, where Rust would panic on a null; the
//     price queries exclude nulls, so this cannot arise on real data.
//   - buy[i] == 0 guards (marubozu and its trend-following variant)
//     are kept as written: they stop a fresh signal when the previous
//     bar already signalled the same side.
//
//  One correction vs the Rust source (Roger: correctness over exact
//  comparability, 2026-11-15):
//   - tweezers: the Rust body checks are signed — (cl - op) on the
//     current bar and (cl_1 - op_1) on the previous one — so in each
//     branch one of the two checks is vacuous (a bearish current bar
//     always has cl - op < body; a bearish previous bar always has
//     cl_1 - op_1 < body). The pattern's intent is two SMALL bodies,
//     and hammer in the same Rust file uses f64::abs for exactly this
//     quantity, so the previous bar is checked with fabs() here and
//     the current bar with its directional body (op - cl) on the
//     bearish side. Everything else is as written.
// ============================================================================

#include "mfpr.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

#include "technical.h"

// The Rust .unwrap_or(fallback) for a possibly-missing (NaN) value.
static double val_or(double v, double fallback) {
    return std::isnan(v) ? fallback : v;
}

// ---------------------------------------------------------------------------
//  get_body / get_wick — price-scale thresholds. The Rust versions are
//  match expressions, so the arms are tried in order: in get_wick the
//  (2, 5] range yields 0.0002 (first arm), not 0.5 (second arm), and
//  anything outside every arm — including prices <= 0 and NaN — falls
//  through to the default.
// ---------------------------------------------------------------------------
double get_body(double c) {
    if (c > 0.0 && c <= 2.0) return 0.0005;
    if (c > 2.0 && c <= 50.0) return 2.0;
    if (c > 50.0 && c <= 2500.0) return 5.0;
    if (c > 2500.0 && c <= 5000.0) return 10.0;
    return 50.0;
}

double get_wick(double c) {
    if (c > 0.0 && c <= 5.0) return 0.0002;
    if (c > 2.0 && c <= 50.0) return 0.5;
    if (c > 50.0 && c <= 2500.0) return 2.0;
    if (c > 2500.0 && c <= 5000.0) return 3.0;
    return 10.0;
}

// ---------------------------------------------------------------------------
//  contrarian_doji_rsi — a doji candle (|close - open| within 0.5% of
//  the close) with RSI(3) beyond a barrier: below 20 is a buy, above
//  80 a sell. The RSI is tech::rsi (see the file header).
// ---------------------------------------------------------------------------
BuySell contrarian_doji_rsi(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const double upper_barrier = 80.0;
    const double lower_barrier = 20.0;
    const std::size_t lookback_rsi = 3;

    const std::vector<double> indicator = tech::rsi(df.close, lookback_rsi);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i >= lookback_rsi) {
            const double cl = df.close[i];
            const double cl_1 = df.close[i - 1];
            const double op = val_or(df.open[i], cl_1);

            // Bullish
            if (std::fabs(cl - op) < 0.005 * cl && indicator[i] < lower_barrier) {
                out.buy[i + 1] = 1;
            }
            // Bearish
            else if (std::fabs(cl - op) < 0.005 * cl &&
                     indicator[i] > upper_barrier) {
                out.sell[i + 1] = -1;
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  trend_fol_marubozu_k_vol_bands — the marubozu pattern, filtered by
//  the middle line of the K volatility band (lookback 20, multiplier
//  2): a bullish marubozu signals only while the close is BELOW the
//  middle band, a bearish one only while ABOVE it — as written in the
//  Rust source, counterintuitive naming and all.
// ---------------------------------------------------------------------------
BuySell trend_fol_marubozu_k_vol_bands(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const std::size_t lookback = 20;
    const double multiplier = 2.0;

    const std::vector<double> middle_kband = std::get<2>(
        tech::k_volatility_band(df.close, df.high, df.low, lookback, multiplier));

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i >= lookback) {
            const double cl = df.close[i];
            const double cl_1 = df.close[i - 1];
            const double op = val_or(df.open[i], cl_1);
            const double hi = val_or(df.high[i], cl);
            const double lo = val_or(df.low[i], cl);

            // Bullish
            if (cl > op && std::fabs(hi - cl) < 0.005 * cl &&
                std::fabs(lo - op) < 0.005 * cl && cl < middle_kband[i] &&
                out.buy[i] == 0) {
                out.buy[i + 1] = 1;
            }
            // Bearish
            else if (cl < op && std::fabs(hi - op) < 0.005 * cl &&
                     std::fabs(lo - cl) < 0.005 * cl && cl > middle_kband[i] &&
                     out.sell[i] == 0) {
                out.sell[i + 1] = -1;
            }
        }
    }
    return out;
}

// ===========================================================================
//  The rest of mfpr.rs, ported 2026-11-16. Same conventions as above.
//  Corrections vs the Rust source are marked BUG FIXED at the function;
//  two suspect spots are ported as written and marked SUSPECT — see
//  inside_up_down and quintuplets.
// ===========================================================================

// ---------------------------------------------------------------------------
//  hikkake — the bar 3 back is an inside bar (higher low, lower high
//  than bar 4 back) that first broke one way; the current close breaks
//  back through bar 3's far extreme. No signal guards, as written.
// ---------------------------------------------------------------------------
BuySell hikkake(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 5) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double cl_4 = close[i - 4];
        const double cl_5 = close[i - 5];
        const double op = val_or(open[i], cl_1);
        const double op_4 = val_or(open[i - 4], cl_5);
        const double hi_1 = val_or(high[i - 1], cl_1);
        const double hi_2 = val_or(high[i - 2], cl_2);
        const double hi_3 = val_or(high[i - 3], cl_3);
        const double hi_4 = val_or(high[i - 4], cl_4);
        const double lo_1 = val_or(low[i - 1], cl_1);
        const double lo_2 = val_or(low[i - 2], cl_2);
        const double lo_3 = val_or(low[i - 3], cl_3);
        const double lo_4 = val_or(low[i - 4], cl_4);

        if (cl > hi_3 && cl > cl_4 && lo_1 < op && cl_1 < cl && hi_1 < hi_3 && lo_2 < op &&
            cl_2 < cl && hi_2 < hi_3 && hi_3 < hi_4 && lo_3 > lo_4 && cl_4 > op_4) {
            out.buy[i + 1] = 1;
        } else if (cl < lo_3 && cl < cl_4 && hi_1 > op && cl_1 > cl && lo_1 > lo_3 &&
                   hi_2 > op && cl_2 > cl && lo_2 > lo_3 && lo_3 > lo_4 && hi_3 < hi_4 &&
                   cl_4 < op_4) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  tasuki — three-bar gap pattern: the current close sits below both
//  prior opens (buy form) while the prior closes step down through
//  their opens. No signal guards, as written. (candlestick_tasuki and
//  heikin_ashi_tasuki below differ at the third comparison.)
// ---------------------------------------------------------------------------
BuySell tasuki(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 3) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);

        if (cl < op && cl < op_1 && cl > cl_2 && cl_1 > op_1 && op_1 > cl_2 && cl_2 > op_2) {
            out.buy[i + 1] = 1;
        } else if (cl > op && cl > op_1 && cl < cl_2 && cl_1 < op_1 && op_1 < cl_2 &&
                   cl_2 < op_2) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  three_candles — three same-direction candles, each body larger than
//  the price-scale threshold, closes stepping the same way.
// ---------------------------------------------------------------------------
BuySell three_candles(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    if (len < 2) return out;
    const auto& open = df.open;
    const auto& close = df.close;

    const double body = get_body(close[1]);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 3) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);

        if ((cl - op) > body && (cl_1 - op_1) > body && (cl_2 - op_2) > body && cl > cl_1 &&
            cl_1 > cl_2 && cl_2 > cl_3 && out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        } else if ((op - cl) > body && (op_1 - cl_1) > body && (op_2 - cl_2) > body &&
                   cl < cl_1 && cl_1 < cl_2 && cl_2 < cl_3 && out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  three_methods — a strong bar 4 back, three small bars held inside
//  its range, then a break of its far extreme. Ported as written: both
//  branches key on bar 4 being bullish and the current bar closing up;
//  the branches differ in which of bar 4's extremes the middle bars
//  respect. No signal guards, as written.
// ---------------------------------------------------------------------------
BuySell three_methods(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 5) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double cl_4 = close[i - 4];
        const double cl_5 = close[i - 5];
        const double op = val_or(open[i], cl_1);
        const double op_4 = val_or(open[i - 4], cl_5);
        const double hi = val_or(high[i], cl);
        const double hi_1 = val_or(high[i - 1], cl_1);
        const double hi_2 = val_or(high[i - 2], cl_2);
        const double hi_3 = val_or(high[i - 3], cl_3);
        const double hi_4 = val_or(high[i - 4], cl_4);
        const double lo = val_or(low[i], cl);
        const double lo_1 = val_or(low[i - 1], cl_1);
        const double lo_2 = val_or(low[i - 2], cl_2);
        const double lo_3 = val_or(low[i - 3], cl_3);
        const double lo_4 = val_or(low[i - 4], cl_4);

        if (cl > op && cl > hi_4 && lo < lo_1 && cl_1 < cl_4 && lo_1 > lo_4 && cl_2 < cl_4 &&
            lo_2 > lo_4 && cl_3 < cl_4 && lo_3 > lo_4 && cl_4 > op_4) {
            out.buy[i + 1] = 1;
        } else if (cl > op && cl > lo_4 && hi < hi_1 && cl_1 < cl_4 && hi_1 > hi_4 &&
                   cl_2 < cl_4 && hi_2 > hi_4 && cl_3 < cl_4 && hi_3 > hi_4 && cl_4 > op_4) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  bottle — an up candle whose open sits within 0.5% of one extreme,
//  after another up candle it opened below. The two branches differ
//  only in which extreme the open hugs (low = buy form, high = sell
//  form); both require up candles, as written.
// ---------------------------------------------------------------------------
BuySell bottle(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 2) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double hi = val_or(high[i], cl);
        const double lo = val_or(low[i], cl);

        if (cl > op && std::fabs(op - lo) < 0.005 * cl && cl_1 > op_1 && op < cl_1 &&
            out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        } else if (cl > op && std::fabs(op - hi) < 0.005 * cl && cl_1 > op_1 && op < cl_1 &&
                   out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  double_trouble — two rising (or falling) candles, the current body
//  bigger than the previous one, and the previous bar's range more
//  than twice the ATR(lookback). Registered via double_trouble_1
//  ("double_trouble", lookback 1). The ATR is read at bar i, as
//  written (the heikin_ashi_ variant reads bar i - 1).
// ---------------------------------------------------------------------------
static BuySell double_trouble_impl(const Frame& df, std::size_t lookback) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    const auto atr = tech::atr(close, high, low, lookback);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 2) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double hi_1 = val_or(high[i - 1], cl_1);
        const double lo_1 = val_or(low[i - 1], cl_1);

        if (cl > op && cl > cl_1 && cl_1 > op_1 && (hi_1 - lo_1) > 2.0 * atr[i] &&
            (cl - op) > (cl_1 - op_1) && out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        } else if (cl < op && cl < cl_1 && cl_1 < op_1 && (hi_1 - lo_1) > 2.0 * atr[i] &&
                   (cl - op) > (cl_1 - op_1) && out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

BuySell double_trouble_1(const Frame& df, double /*param*/) {
    return double_trouble_impl(df, 1);
}

// ---------------------------------------------------------------------------
//  quintuplets — five candles with bodies under a fixed threshold,
//  closes stepping one way. The threshold is the variant's constant
//  (0.0005 / 2 / 10 / 50), NOT the price-scale get_body.
//
//  SUSPECT, ported as written: in the bearish branch only the current
//  bar's direction checks are flipped — bars 1..4 back still require
//  cl > op and rising closes, so their (op - cl) body checks are
//  negative and pass vacuously. The bullish branch binds all five
//  body checks. If the intent was the clean mirror (five bearish
//  small bodies, falling closes), the direction checks on bars 1..4
//  need flipping too — say the word and it is a small edit.
// ---------------------------------------------------------------------------
static BuySell quintuplets_impl(const Frame& df, double body) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 5) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double cl_4 = close[i - 4];
        const double cl_5 = close[i - 5];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);
        const double op_3 = val_or(open[i - 3], cl_4);
        const double op_4 = val_or(open[i - 4], cl_5);

        if (cl > op && cl > cl_1 && (cl - op) < body && cl_1 > op_1 && cl_1 > cl_2 &&
            (cl_1 - op_1) < body && cl_2 > op_2 && cl_2 > cl_3 && (cl_2 - op_2) < body &&
            cl_3 > op_3 && cl_3 > cl_4 && (cl_3 - op_3) < body && cl_4 > op_4 &&
            (cl_4 - op_4) < body && out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        } else if (cl < op && cl < cl_1 && (op - cl) < body && cl_1 > op_1 && cl_1 > cl_2 &&
                   (op_1 - cl_1) < body && cl_2 > op_2 && cl_2 > cl_3 && (op_2 - cl_2) < body &&
                   cl_3 > op_3 && cl_3 > cl_4 && (op_3 - cl_3) < body && cl_4 > op_4 &&
                   (op_4 - cl_4) < body && out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

BuySell quintuplets_0005(const Frame& df, double /*param*/) {
    return quintuplets_impl(df, 0.0005);
}
BuySell quintuplets_2(const Frame& df, double /*param*/) {
    return quintuplets_impl(df, 2.0);
}
BuySell quintuplets_10(const Frame& df, double /*param*/) {
    return quintuplets_impl(df, 10.0);
}
BuySell quintuplets_50(const Frame& df, double /*param*/) {
    return quintuplets_impl(df, 50.0);
}

// ---------------------------------------------------------------------------
//  slingshot — the current close breaks above the two prior highs
//  after bar 2 dipped under bar 3's high (buy form); mirror below.
//  No signal guards, as written.
// ---------------------------------------------------------------------------
BuySell slingshot(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 4) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double op = val_or(open[i], cl_1);
        const double op_2 = val_or(open[i - 2], cl_3);
        const double hi_1 = val_or(high[i - 1], cl_1);
        const double hi_2 = val_or(high[i - 2], cl_2);
        const double hi_3 = val_or(high[i - 3], cl_3);
        const double lo = val_or(low[i], cl);
        const double lo_2 = val_or(low[i - 2], cl_2);
        const double lo_3 = val_or(low[i - 3], cl_3);

        if (cl > hi_1 && cl > hi_2 && lo < hi_3 && cl > op && cl_1 > hi_3 && lo_2 > lo_3 &&
            cl_2 > op_2 && cl_2 > hi_3 && hi_1 < hi_2) {
            out.buy[i + 1] = 1;
        } else if (cl < hi_1 && cl < hi_2 && lo > hi_3 && cl < op && cl_1 < hi_3 &&
                   lo_2 < lo_3 && cl_2 < op_2 && cl_2 < hi_3 && hi_1 > hi_2) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  abandoned_baby — a doji bar 1 back gapped wholly beyond the current
//  bar's far extreme and bar 2's far extreme, against bar 2's
//  direction. No signal guards, as written.
// ---------------------------------------------------------------------------
BuySell abandoned_baby(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 3) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);
        const double hi = val_or(high[i], cl);
        const double hi_1 = val_or(high[i - 1], cl_1);
        const double hi_2 = val_or(high[i - 2], cl_2);
        const double lo = val_or(low[i], cl);
        const double lo_1 = val_or(low[i - 1], cl_1);
        const double lo_2 = val_or(low[i - 2], cl_2);

        if (cl > op && std::fabs(cl_1 - op_1) < 0.005 * cl && hi_1 < lo && hi_1 < lo_2 &&
            cl_2 < op_2) {
            out.buy[i + 1] = 1;
        } else if (cl < op && std::fabs(cl_1 - op_1) < 0.005 * cl && lo_1 > hi &&
                   lo_1 > hi_2 && cl_2 > op_2) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  harami_flexible — bar 1's body sits inside bar 2's body (the
//  "flexible" form checks the body overlap loosely plus the current
//  bar's range inside bar 1's), against bar 2's direction. No signal
//  guards, as written.
// ---------------------------------------------------------------------------
BuySell harami_flexible(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 3) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);
        const double hi = val_or(high[i], cl);
        const double hi_1 = val_or(high[i - 1], cl_1);
        const double lo = val_or(low[i], cl);
        const double lo_1 = val_or(low[i - 1], cl_1);

        if (cl < op_1 && op > cl_1 && hi < hi_1 && lo > lo_1 && cl > op && cl_1 < op_1 &&
            cl_2 < op_2) {
            out.buy[i + 1] = 1;
        } else if (cl > op_1 && op < cl_1 && hi < hi_1 && lo > lo_1 && cl < op &&
                   cl_1 > op_1 && cl_2 > op_2) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  harami_strict — the current bar's whole range sits inside bar 1's
//  body, against bars 1 and 2's direction. (The Rust code computes
//  get_body/get_wick here and never uses them.) No signal guards.
// ---------------------------------------------------------------------------
BuySell harami_strict(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 3) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);
        const double hi = val_or(high[i], cl);
        const double lo = val_or(low[i], cl);

        if (cl > op && hi < op_1 && lo > cl_1 && cl_1 < op_1 && cl_2 < op_2) {
            out.buy[i + 1] = 1;
        } else if (cl < op && hi < cl_1 && lo > op_1 && cl_1 > op_1 && cl_2 > op_2) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  inside_up_down — SUSPECT, ported exactly as written. The bullish
//  branch can never fire: it requires cl_1 < op_2 AND cl_1 > op_2, and
//  ends with op > op (a value greater than itself). The bearish branch
//  is at least satisfiable. Unlike the tower fix below, the intended
//  bullish form is not forced by the mirror — several of its clauses
//  could be the mistyped one — so it is left untouched for Roger to
//  say what the pattern should be.
// ---------------------------------------------------------------------------
BuySell inside_up_down(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    if (len < 2) return out;
    const auto& open = df.open;
    const auto& close = df.close;

    const double body = get_body(close[1]);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 3) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);

        if (cl_2 < op_2 && std::fabs(op_2 - cl_2) > body && cl_1 < op_2 && op_1 > cl_2 &&
            cl_1 > op_2 && cl > op_2 && op > op) {
            out.buy[i + 1] = 1;
        } else if (cl_2 > op_2 && std::fabs(cl_2 - op_2) > body && cl_1 > op_2 &&
                   op_1 < cl_2 && cl_1 < op_1 && cl < op_2 && cl < op &&
                   std::fabs(op - cl) > body) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  on_neck — the current close lands within 0.5% of the prior close,
//  opening beyond it against bar 1's direction. No signal guards.
// ---------------------------------------------------------------------------
BuySell on_neck(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 2) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);

        if (cl > op && std::fabs(close[i] - close[i - 1]) < 0.005 * cl && op < cl_1 &&
            cl_1 < op_1) {
            out.buy[i + 1] = 1;
        } else if (cl < op && std::fabs(close[i] - close[i - 1]) < 0.005 * cl && op > cl_1 &&
                   cl_1 > op_1) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  spinning_top_orig — a strong current bar after a spinning-top bar 1
//  (both wicks beyond the wick threshold, body under it) and a strong
//  bar 2 the other way. The bar-1 wick/body terms read the raw series
//  directly, as the Rust code unwraps them. No signal guards.
//  (strategy_config.rs registers an mfpr::spinning_top that is not in
//  the pasted source; this is the _orig variant that is.)
// ---------------------------------------------------------------------------
BuySell spinning_top_orig(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    if (len < 2) return out;
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    const double body = get_body(close[1]);
    const double wick = get_wick(close[1]);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 3) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);

        if ((close[i] - open[i]) > body && (high[i - 1] - close[i - 1]) > wick &&
            (open[i - 1] - low[i - 1]) > wick && (cl_1 - op_1) < body && cl_1 > op_1 &&
            cl_2 < op_2 && (op_2 - cl_2) > body) {
            out.buy[i + 1] = 1;
        } else if ((op - cl) > body && (high[i - 1] - open[i - 1]) > wick &&
                   (close[i - 1] - low[i - 1]) > wick && (op_1 - cl_1) < body && cl_1 < op_1 &&
                   cl_2 > op_2 && (cl_2 - op_2) > body) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  stick_sandwich — an outside current bar around a middle bar, with
//  bar 2 an outside bar the other way and bar 3 stepping on. No
//  signal guards, as written.
// ---------------------------------------------------------------------------
BuySell stick_sandwich(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 4) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double cl_4 = close[i - 4];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);
        const double op_3 = val_or(open[i - 3], cl_4);
        const double hi = val_or(high[i], cl);
        const double hi_1 = val_or(high[i - 1], cl_1);
        const double hi_2 = val_or(high[i - 2], cl_2);
        const double lo = val_or(low[i], cl);
        const double lo_1 = val_or(low[i - 1], cl_1);
        const double lo_2 = val_or(low[i - 2], cl_2);

        if (cl < op && hi > hi_1 && lo < lo_1 && cl_1 > op_1 && cl_2 < op_2 && hi_2 > hi_1 &&
            lo_2 < lo_1 && cl_2 < cl_3 && cl_3 < op_3) {
            out.buy[i + 1] = 1;
        } else if (cl > op && hi > hi_1 && lo < lo_1 && cl_1 < op_1 && cl_2 > op_2 &&
                   hi_2 > hi_1 && lo_2 < lo_1 && cl_2 > cl_3 && cl_3 > op_3) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  tower — a big directional bar after a three-bar base whose middle
//  bar made the extreme, against a big bar 4 back.
//
//  BUG FIXED: the Rust bearish branch opens with
//      cl > op && (op - cl) > body
//  — with cl > op, (op - cl) is negative and can never exceed the
//  positive body threshold, so the branch is dead. The bullish branch
//  (cl > op && (cl - op) > body) shows the intended shape; the first
//  clause below is cl < op. The cross-bar terms are kept as written:
//  bullish requires (op_4 - cl) > body, bearish (cl_4 - op) > body.
// ---------------------------------------------------------------------------
BuySell tower(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    if (len < 2) return out;
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    const double body = get_body(close[1]);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 5) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double cl_4 = close[i - 4];
        const double cl_5 = close[i - 5];
        const double op = val_or(open[i], cl_1);
        const double op_4 = val_or(open[i - 4], cl_5);
        const double hi_1 = val_or(high[i - 1], cl_1);
        const double hi_2 = val_or(high[i - 2], cl_2);
        const double hi_3 = val_or(high[i - 3], cl_3);
        const double lo_1 = val_or(low[i - 1], cl_1);
        const double lo_2 = val_or(low[i - 2], cl_2);
        const double lo_3 = val_or(low[i - 3], cl_3);

        if (cl > op && (cl - op) > body && lo_2 < lo_1 && lo_2 < lo_3 && cl_4 < op_4 &&
            (op_4 - cl) > body) {
            out.buy[i + 1] = 1;
        } else if (cl < op && (op - cl) > body && hi_2 < hi_1 && hi_2 < hi_3 &&
                   cl_4 < op_4 && (close[i - 4] - open[i]) > body) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  blockade — three bars trade inside bar 3's body range on one side,
//  then the current bar breaks bar 3's far extreme. No signal guards.
// ---------------------------------------------------------------------------
BuySell blockade(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 4) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double cl_4 = close[i - 4];
        const double op = val_or(open[i], cl_1);
        const double op_3 = val_or(open[i - 3], cl_4);
        const double hi = val_or(high[i], cl);
        const double hi_1 = val_or(high[i - 1], cl_1);
        const double hi_2 = val_or(high[i - 2], cl_2);
        const double hi_3 = val_or(high[i - 3], cl_3);
        const double lo = val_or(low[i], cl);
        const double lo_1 = val_or(low[i - 1], cl_1);
        const double lo_2 = val_or(low[i - 2], cl_2);
        const double lo_3 = val_or(low[i - 3], cl_3);

        if (close[i - 3] < op_3 && cl_2 < op_3 && lo_2 > lo_3 && lo_2 < cl_3 && lo_1 > lo_3 &&
            lo_1 < cl_3 && lo > lo_3 && lo < cl_3 && cl > op && cl > hi_3) {
            out.buy[i + 1] = 1;
        } else if (close[i - 3] > op_3 && cl_2 > op_3 && hi_2 < hi_3 && hi_2 > cl_3 &&
                   hi_1 < hi_3 && hi_1 > cl_3 && hi < hi_3 && hi > cl_3 && cl < op &&
                   cl < hi_3) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  doppleganger — bars i and i-1 share their high and low within 0.5%
//  after bar 2 closed on one side of its open. The high/low matches
//  read the raw series directly, as written. No signal guards.
// ---------------------------------------------------------------------------
BuySell doppleganger(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 3) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_3 = close[i - 3];
        const double op_2 = val_or(open[i - 2], cl_3);

        if (close[i - 2] < op_2 && cl_1 < op_2 &&
            std::fabs(high[i] - high[i - 1]) < 0.005 * cl &&
            std::fabs(low[i] - low[i - 1]) < 0.005 * cl) {
            out.buy[i + 1] = 1;
        } else if (close[i - 2] > op_2 && cl_1 > op_2 &&
                   std::fabs(high[i] - high[i - 1]) < 0.005 * cl &&
                   std::fabs(low[i] - low[i - 1]) < 0.005 * cl) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  euphoria — three same-direction bars with growing bodies, closes
//  stepping: the "buy" form is three DOWN bars with growing bodies
//  (exhaustion), the sell form three up bars. Ported as written,
//  including the first clause reading the raw open (the Rust code
//  unwraps it) while the body terms use the fallback open. Note the
//  sell form's body-growth terms (op - cl) are negative on up bars,
//  so they order the bodies by shrinking size — same as written in
//  heikin_ashi_euphoria below.
// ---------------------------------------------------------------------------
BuySell euphoria(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 3) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);

        if (open[i] > cl && op_1 > cl_1 && op_2 > cl_2 && cl < cl_1 && cl_1 < cl_2 &&
            (op - cl) > (op_1 - cl_1) && (op_1 - cl_1) > (op_2 - cl_2)) {
            out.buy[i + 1] = 1;
        } else if (open[i] < cl && op_1 < cl_1 && op_2 < cl_2 && cl > cl_1 && cl_1 > cl_2 &&
                   (op - cl) > (op_1 - cl_1) && (op_1 - cl_1) > (op_2 - cl_2)) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  shrinking — three bars with shrinking bodies and stepping extremes
//  after an opposite bar 4, then the current bar breaks bar 3's far
//  extreme. No signal guards, as written.
// ---------------------------------------------------------------------------
BuySell shrinking(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 5) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double cl_4 = close[i - 4];
        const double cl_5 = close[i - 5];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);
        const double op_3 = val_or(open[i - 3], cl_4);
        const double op_4 = val_or(open[i - 4], cl_5);
        const double hi_1 = val_or(high[i - 1], cl_1);
        const double hi_2 = val_or(high[i - 2], cl_2);
        const double hi_3 = val_or(high[i - 3], cl_3);
        const double lo_1 = val_or(low[i - 1], cl_1);
        const double lo_2 = val_or(low[i - 2], cl_2);
        const double lo_3 = val_or(low[i - 3], cl_3);

        if (cl_4 < op_4 && cl > op && cl > hi_3 && std::fabs(cl_3 - op_3) < std::fabs(cl_4 - op_4) &&
            std::fabs(cl_2 - op_2) < std::fabs(cl_3 - op_3) &&
            std::fabs(cl_1 - op_1) < std::fabs(cl_2 - op_2) && hi_1 < hi_2 && hi_2 < hi_3) {
            out.buy[i + 1] = 1;
        } else if (cl_4 > op_4 && cl < op && cl < lo_3 &&
                   std::fabs(cl_3 - op_3) < std::fabs(cl_4 - op_4) &&
                   std::fabs(cl_2 - op_2) < std::fabs(cl_3 - op_3) &&
                   std::fabs(cl_1 - op_1) < std::fabs(cl_2 - op_2) && lo_1 > lo_2 &&
                   lo_2 > lo_3) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  heikin_ashi_double_trouble — the double_trouble shape on the
//  CURRENT bar's range (not the previous bar's), against ATR(1) read
//  at bar i - 1. (Also no actual Heikin-Ashi values, as written.)
// ---------------------------------------------------------------------------
BuySell heikin_ashi_double_trouble(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    const auto atr = tech::atr(close, high, low, 1);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 2) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double hi = val_or(high[i], cl);
        const double lo = val_or(low[i], cl);

        if (cl > op && cl > cl_1 && cl_1 > op_1 && (hi - lo) > 2.0 * atr[i - 1] &&
            (cl - op) > (cl_1 - op_1) && out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        } else if (cl < op && cl < cl_1 && cl_1 < op_1 && (hi - lo) > 2.0 * atr[i - 1] &&
                   (cl - op) > (cl_1 - op_1) && out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  heikin_ashi_euphoria — euphoria with the fallback open used in the
//  first clause too; otherwise identical. No signal guards.
// ---------------------------------------------------------------------------
BuySell heikin_ashi_euphoria(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 3) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);

        if (op > cl && op_1 > cl_1 && op_2 > cl_2 && cl < cl_1 && cl_1 < cl_2 &&
            (op - cl) > (op_1 - cl_1) && (op_1 - cl_1) > (op_2 - cl_2)) {
            out.buy[i + 1] = 1;
        } else if (op < cl && op_1 < cl_1 && op_2 < cl_2 && cl > cl_1 && cl_1 > cl_2 &&
                   (op - cl) > (op_1 - cl_1) && (op_1 - cl_1) > (op_2 - cl_2)) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  heikin_ashi_tasuki — the tasuki shape with the third comparison
//  flipped vs tasuki (cl < cl_2 in the buy form). candlestick_tasuki
//  below is identical to this one. No signal guards.
// ---------------------------------------------------------------------------
BuySell heikin_ashi_tasuki(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 3) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);

        if (cl < op && cl < op_1 && cl < cl_2 && cl_1 > op_1 && op_1 > cl_2 && cl_2 > op_2) {
            out.buy[i + 1] = 1;
        } else if (cl > op && cl > op_1 && cl > cl_2 && cl_1 < op_1 && op_1 < cl_2 &&
                   cl_2 < op_2) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  candlestick_double_trouble — the heikin_ashi_double_trouble shape
//  with the ATR multiple taken from param (registered at 2.0).
//
//  BUG FIXED: the Rust sell branch guards on buy.get(i) instead of
//  sell.get(i) — a copy-paste slip (both the live and the commented-
//  out versions have it; the sibling functions all guard their own
//  side). With the wrong guard, a sell is suppressed whenever a buy
//  already sits on bar i, and repeat sells are not guarded at all.
//  The sell below checks sell[i] == 0, like every sibling.
// ---------------------------------------------------------------------------
BuySell candlestick_double_trouble(const Frame& df, double param) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    const auto atr = tech::atr(close, high, low, 1);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 2) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double hi = val_or(high[i], cl);
        const double lo = val_or(low[i], cl);

        if (cl > op && cl > cl_1 && cl_1 > op_1 && (hi - lo) > param * atr[i - 1] &&
            (cl - op) > (cl_1 - op_1) && out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        } else if (cl < op && cl < cl_1 && cl_1 < op_1 && (hi - lo) > param * atr[i - 1] &&
                   (cl - op) > (cl_1 - op_1) && out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  candlestick_tasuki — identical to heikin_ashi_tasuki above.
// ---------------------------------------------------------------------------
BuySell candlestick_tasuki(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 3) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);

        if (cl < op && cl < op_1 && cl < cl_2 && cl_1 > op_1 && op_1 > cl_2 && cl_2 > op_2) {
            out.buy[i + 1] = 1;
        } else if (cl > op && cl > op_1 && cl > cl_2 && cl_1 < op_1 && op_1 < cl_2 &&
                   cl_2 < op_2) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  trend_following_3candle_ma — three_candles with the current close
//  also on the matching side of SMA(100). Registered as
//  "trend_fol_3candle_ma" in all_strategies.
// ---------------------------------------------------------------------------
BuySell trend_following_3candle_ma(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    if (len < 2) return out;
    const auto& open = df.open;
    const auto& close = df.close;

    const std::size_t lookback = 100;
    const auto ma = tech::sma(close, lookback);
    const double body = get_body(close[1]);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);

        if ((cl - op) > body && (cl_1 - op_1) > body && (cl_2 - op_2) > body && cl > cl_1 &&
            cl_1 > cl_2 && cl_2 > cl_3 && cl > ma[i] && out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        } else if ((op - cl) > body && (op_1 - cl_1) > body && (op_2 - cl_2) > body &&
                   cl < cl_1 && cl_1 < cl_2 && cl_2 < cl_3 && cl < ma[i] && out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  trend_fol_bottle_stoch — the bottle shape (with absolute 0.01 wick
//  thresholds, as written — not scaled by price) plus the stochastic
//  line above the prior bar's signal line. Both branches use the
//  bullish bottle body conditions, as in bottle itself.
// ---------------------------------------------------------------------------
BuySell trend_fol_bottle_stoch(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    const std::size_t lookback = 14;
    const auto so = tech::stochastic_oscillator(close, high, low, lookback, true, true, 3, 3);
    const auto& stoch = std::get<1>(so);
    const auto& signal = std::get<2>(so);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double hi = val_or(high[i], cl);
        const double lo = val_or(low[i], cl);

        if (cl > op && std::fabs(op - lo) < 0.01 && cl_1 > op_1 && op < cl_1 &&
            stoch[i] > signal[i - 1] && out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        } else if (cl > op && std::fabs(op - hi) < 0.01 && cl_1 > op_1 && op < cl_1 &&
                   stoch[i] > signal[i - 1] && out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  trend_fol_2trouble_rsi — the double_trouble shape on the current
//  bar's range vs ATR(10) at bar i - 1, gated by RSI(14) vs 50.
// ---------------------------------------------------------------------------
BuySell trend_fol_2trouble_rsi(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    const std::size_t lookback_atr = 10;
    const std::size_t lookback_rsi = 14;
    const auto atr = tech::atr(close, high, low, lookback_atr);
    const auto rsi = tech::rsi(close, lookback_rsi);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback_rsi) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double hi = val_or(high[i], cl);
        const double lo = val_or(low[i], cl);

        if (cl > op && cl > cl_1 && cl_1 > op_1 && (hi - lo) > 2.0 * atr[i - 1] &&
            (cl - op) > (cl_1 - op_1) && out.buy[i] == 0 && rsi[i] > 50.0) {
            out.buy[i + 1] = 1;
        } else if (cl < op && cl < cl_1 && cl_1 < op_1 && (hi - lo) > 2.0 * atr[i - 1] &&
                   (cl - op) > (cl_1 - op_1) && out.sell[i] == 0 && rsi[i] < 50.0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  trend_fol_h_trend_intensity — the h pattern gated by the Trend
//  Intensity Indicator(20) vs 50. No signal guards, as in h.
// ---------------------------------------------------------------------------
BuySell trend_fol_h_trend_intensity(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    const std::size_t lookback = 20;
    const auto tii = tech::trend_intensity_indicator(close, lookback);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);
        const double hi_1 = val_or(high[i - 1], cl_1);
        const double hi_2 = val_or(high[i - 2], cl_2);
        const double lo = val_or(low[i], cl);
        const double lo_1 = val_or(low[i - 1], cl_1);
        const double lo_2 = val_or(low[i - 2], cl_2);

        if (cl > op && cl > cl_1 && lo > lo_1 && std::fabs(cl_1 - op_1) < 0.005 * cl &&
            cl_2 > op_2 && hi_2 < hi_1 && tii[i] > 50.0) {
            out.buy[i + 1] = 1;
        } else if (cl < op && cl < cl_1 && lo < lo_1 && std::fabs(cl_1 - op_1) < 0.005 * cl &&
                   cl_2 < op_2 && lo_2 > lo_1 && tii[i] < 50.0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  contrarian_barrier_rsi_atr — the piercing pattern gated by
//  RSI-of-ATR (all lookbacks 5) beyond the 20/80 barriers. The Rust
//  call passes (atr, rsi, rsi_atr) lookbacks positionally as 5/5/5,
//  so the order is moot. No signal guards, as written.
// ---------------------------------------------------------------------------
BuySell contrarian_barrier_rsi_atr(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& close = df.close;

    const double upper_barrier = 80.0;
    const double lower_barrier = 20.0;
    const auto indicator = tech::rsi_atr(df.close, df.high, df.low, 5, 5, 5);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 5) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);

        if (cl > op && cl < op_1 && cl > cl_1 && op < cl_1 && cl_1 < op_1 && cl_2 < op_2 &&
            indicator[i] < lower_barrier) {
            out.buy[i + 1] = 1;
        } else if (cl < op && cl > op_1 && cl < cl_1 && op > cl_1 && cl_1 > op_1 &&
                   cl_2 > op_2 && indicator[i] > upper_barrier) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  contrarian_engulfing_bbands — the engulfing pattern with the close
//  beyond the 1-sigma Bollinger(20) band on the entry side. No
//  signal guards, as written.
// ---------------------------------------------------------------------------
BuySell contrarian_engulfing_bbands(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& close = df.close;

    const std::size_t lookback = 20;
    const auto bb = tech::bollinger_bands(close, lookback, 1.0);
    const auto& upper = bb.first;
    const auto& lower = bb.second;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);

        if (cl > op && op < cl_1 && cl > op_1 && cl_1 < op_1 && cl_2 < op_2 && cl < lower[i]) {
            out.buy[i + 1] = 1;
        } else if (cl < op && op > cl_1 && cl < op_1 && cl_1 > op_1 && cl_2 > op_2 &&
                   cl > upper[i]) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  contrarian_euphoria_k_env — the euphoria pattern with the close
//  inside an 800-bar SMA envelope of the highs and lows. Needs 800+
//  bars before it can fire. No signal guards, as written.
// ---------------------------------------------------------------------------
BuySell contrarian_euphoria_k_env(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& close = df.close;

    const std::size_t lookback = 800;
    const auto lower_env = tech::sma(df.low, lookback);
    const auto upper_env = tech::sma(df.high, lookback);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);

        if (open[i] > cl && op_1 > cl_1 && op_2 > cl_2 && cl < cl_1 && cl_1 < cl_2 &&
            (op - cl) > (op_1 - cl_1) && (op_1 - cl_1) > (op_2 - cl_2) && cl > lower_env[i] &&
            cl < upper_env[i]) {
            out.buy[i + 1] = 1;
        } else if (open[i] < cl && op_1 < cl_1 && op_2 < cl_2 && cl > cl_1 && cl_1 > cl_2 &&
                   (op - cl) > (op_1 - cl_1) && (op_1 - cl_1) > (op_2 - cl_2) &&
                   cl > lower_env[i] && cl < upper_env[i]) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  contrarian_piercing_stoch — the piercing pattern gated by the raw
//  stochastic %K (lookback 3) beyond the 20/80 barriers. The Rust
//  code takes the oscillator's FIRST series (raw %K * 100). No
//  signal guards, as written.
// ---------------------------------------------------------------------------
BuySell contrarian_piercing_stoch(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& close = df.close;

    const double upper_barrier = 80.0;
    const double lower_barrier = 20.0;
    const std::size_t lookback = 3;
    const auto so = tech::stochastic_oscillator(df.close, df.high, df.low, lookback, true, true, 3, 3);
    const auto& indicator = std::get<0>(so);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);

        if (cl > op && cl < op_1 && cl > cl_1 && op < cl_1 && cl_1 < op_1 && cl_2 < op_2 &&
            indicator[i] < lower_barrier) {
            out.buy[i + 1] = 1;
        } else if (cl < op && cl > op_1 && cl < cl_1 && op > cl_1 && cl_1 > op_1 &&
                   cl_2 > op_2 && indicator[i] > upper_barrier) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  hammer — the pattern candle is bar i - 1 and bar i confirms it. A
//  small body (below get_body(close[1])) with a lower wick longer than
//  twice get_wick(close[1]) and the close within 0.5% of the high is a
//  hammer (bullish, after a down candle at i - 2); the mirror — long
//  upper wick, close within 0.5% of the low — is the bearish shooting
//  star form, as written.
// ---------------------------------------------------------------------------
BuySell hammer(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    if (len < 2) return out;

    const double body = get_body(df.close[1]);
    const double wick = get_wick(df.close[1]);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i >= 4) {
            const double cl = df.close[i];
            const double cl_1 = df.close[i - 1];
            const double cl_2 = df.close[i - 2];
            const double cl_3 = df.close[i - 3];
            const double op = val_or(df.open[i], cl_1);
            const double op_1 = val_or(df.open[i - 1], cl_2);
            const double op_2 = val_or(df.open[i - 2], cl_3);

            // Bullish
            if (cl > op && std::fabs(cl_1 - op_1) < body &&
                (std::min(cl_1, op_1) - df.low[i - 1]) > 2.0 * wick &&
                std::fabs(cl_1 - df.high[i - 1]) < 0.005 * cl && cl_2 < op_2) {
                out.buy[i + 1] = 1;
            }
            // Bearish
            else if (cl < op && std::fabs(cl_1 - op_1) < body &&
                     (df.high[i - 1] - std::max(cl_1, op_1)) > 2.0 * wick &&
                     std::fabs(cl_1 - df.low[i - 1]) < 0.005 * cl &&
                     cl_2 > op_2) {
                out.sell[i + 1] = -1;
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  h — a doji-like bar 1 back (body under 0.5%) between two directional
//  bars: buy when the pattern steps up and bar 2's high is inside bar
//  1's high; sell form mirrors on the lows. No signal guards, as
//  written.
// ---------------------------------------------------------------------------
BuySell h(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 3) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double op = val_or(open[i], cl_1);
        const double op_1 = val_or(open[i - 1], cl_2);
        const double op_2 = val_or(open[i - 2], cl_3);
        const double hi_1 = val_or(high[i - 1], cl_1);
        const double hi_2 = val_or(high[i - 2], cl_2);
        const double lo = val_or(low[i], cl);
        const double lo_1 = val_or(low[i - 1], cl_1);
        const double lo_2 = val_or(low[i - 2], cl_2);

        if (cl > op && cl > cl_1 && lo > lo_1 && std::fabs(cl_1 - op_1) < 0.005 * cl &&
            cl_2 > op_2 && hi_2 < hi_1) {
            out.buy[i + 1] = 1;
        } else if (cl < op && cl < cl_1 && lo < lo_1 && std::fabs(cl_1 - op_1) < 0.005 * cl &&
                   cl_2 < op_2 && lo_2 > lo_1) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}
