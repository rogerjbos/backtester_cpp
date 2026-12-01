// ============================================================================
//  strategies/trend_following.cpp — trend-following strategies.
//  (Counterpart of the Rust src/signals/trend_following.rs.)
// ============================================================================

#include "trend_following.h"

#include <cmath>
#include <cstddef>
#include <vector>

#include "sample.h"
#include "technical.h"

// ---------------------------------------------------------------------------
//  sma200_structure — a line-for-line port of the Rust version.
//
//  200-day SMA + market structure (Trading Momentum, after Weinstein /
//  O'Neil / Shannon). Structure is read off confirmed swing pivots
//  (fractal, SWING bars each side; a pivot at bar j is only known at bar
//  j + SWING, so there is a built-in confirmation lag and no lookahead):
//
//    uptrend   : last pivot high > prior pivot high AND
//                last pivot low  > prior pivot low      (HH + HL)
//    downtrend : mirror                                  (LH + LL)
//
//  Signals fire only on the bar structure FLIPS, not while it persists:
//    buy  — flip to uptrend   AND close > SMA(param)
//    sell — flip to downtrend AND close < SMA(param)
//  param = SMA length, default 200. Signals are written to bar i + 1.
// ---------------------------------------------------------------------------
BuySell sma200_structure(const Frame& df, double param) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t sma_len = param > 0.0 ? static_cast<std::size_t>(param) : 200;
    const std::size_t SWING = 5;
    const std::size_t warmup = sma_len + SWING + 1;
    if (len <= warmup) return out;

    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;
    auto at = [](const std::vector<double>& v, std::size_t i) {
        return i < v.size() ? v[i] : NAN_D;
    };

    // SMA(sma_len) on close; NaN until a full, clean window exists.
    std::vector<double> sma(len, NAN_D);
    double sum = 0.0;
    std::size_t valid = 0;
    for (std::size_t i = 0; i < len; ++i) {
        const double c = at(close, i);
        if (!std::isnan(c)) { sum += c; ++valid; }
        if (i >= sma_len) {
            const double o = at(close, i - sma_len);
            if (!std::isnan(o)) { sum -= o; --valid; }
        }
        if (i + 1 >= sma_len && valid == sma_len) sma[i] = sum / static_cast<double>(sma_len);
    }

    // Last two confirmed pivot highs / lows; structure: 1 up, -1 down, 0 none.
    double prev_ph = NAN_D, last_ph = NAN_D;
    double prev_pl = NAN_D, last_pl = NAN_D;
    int structure = 0;

    for (std::size_t i = warmup; i + 1 < len; ++i) {
        // Pivot centred at j becomes confirmable at bar i = j + SWING.
        const std::size_t j = i - SWING;
        const double hj = at(high, j);
        const double lj = at(low, j);

        bool is_ph = !std::isnan(hj);
        if (is_ph) {
            for (std::size_t k = j - SWING; k <= j + SWING; ++k) {
                if (k == j) continue;
                const double hk = at(high, k);
                // Ties go to the first occurrence (k < j disqualifies).
                if (std::isnan(hk) || hk > hj || (hk == hj && k < j)) { is_ph = false; break; }
            }
        }
        bool is_pl = !std::isnan(lj);
        if (is_pl) {
            for (std::size_t k = j - SWING; k <= j + SWING; ++k) {
                if (k == j) continue;
                const double lk = at(low, k);
                if (std::isnan(lk) || lk < lj || (lk == lj && k < j)) { is_pl = false; break; }
            }
        }

        bool new_pivot = false;
        if (is_ph) { prev_ph = last_ph; last_ph = hj; new_pivot = true; }
        if (is_pl) { prev_pl = last_pl; last_pl = lj; new_pivot = true; }
        if (!new_pivot || std::isnan(prev_ph) || std::isnan(prev_pl)) continue;

        const bool up = last_ph > prev_ph && last_pl > prev_pl;
        const bool down = last_ph < prev_ph && last_pl < prev_pl;
        const int new_structure = up ? 1 : (down ? -1 : 0);

        const double c_i = at(close, i);
        const double s_i = sma[i];
        if (!std::isnan(c_i) && !std::isnan(s_i)) {
            if (new_structure == 1 && structure != 1 && c_i > s_i && out.buy[i] == 0)
                out.buy[i + 1] = 1;
            if (new_structure == -1 && structure != -1 && c_i < s_i && out.sell[i] == 0)
                out.sell[i + 1] = -1;
        }
        structure = new_structure;
    }
    return out;
}

// ===========================================================================
//  The rest of trend_following.rs, ported 2026-11-16. All of these use
//  the technical.rs helpers (namespace tech), as in the Rust file.
//  Missing-value convention, as in the other modules: a value the Rust
//  code reads with .unwrap_or(x) falls back via val_or below; a value it
//  unwraps outright is read directly (NaN fails the comparisons, and the
//  production price query excludes tickers with null adjusted columns).
// ===========================================================================

static double val_or(double v, double fallback) {
    return std::isnan(v) ? fallback : v;
}

// ---------------------------------------------------------------------------
//  fibonacci_range — the current high must sit above the low 2 bars back
//  but below the lows 3/5/8/13 bars back (Fibonacci offsets) for a buy;
//  mirror for a sell. No signal guards, as written.
// ---------------------------------------------------------------------------
BuySell fibonacci_range(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 13) continue;
        const double cl = close[i];
        const double cl_2 = close[i - 2];
        const double cl_3 = close[i - 3];
        const double cl_5 = close[i - 5];
        const double cl_8 = close[i - 8];
        const double cl_13 = close[i - 13];
        const double hi = val_or(high[i], cl);
        const double hi_2 = val_or(high[i - 2], cl_2);
        const double hi_3 = val_or(high[i - 3], cl_3);
        const double hi_5 = val_or(high[i - 5], cl_5);
        const double hi_8 = val_or(high[i - 8], cl_8);
        const double hi_13 = val_or(high[i - 13], cl_13);
        const double lo = val_or(low[i], cl);
        const double lo_2 = val_or(low[i - 2], cl_2);
        const double lo_3 = val_or(low[i - 3], cl_3);
        const double lo_5 = val_or(low[i - 5], cl_5);
        const double lo_8 = val_or(low[i - 8], cl_8);
        const double lo_13 = val_or(low[i - 13], cl_13);

        if (hi > lo_2 && hi < lo_3 && hi < lo_5 && hi < lo_8 && hi < lo_13) {
            out.buy[i + 1] = 1;
        } else if (lo < hi_2 && lo < hi_3 && lo < hi_5 && lo < hi_8 && lo < hi_13) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  heikin_ashi — a simplified Heikin-Ashi diff: HA close is the bar's
//  (O+H+L+C)/4, HA open is (prior raw open + prior close)/2 — note this
//  is NOT the recursive textbook HA open; ported as written. Signals
//  when the diff flips sign after four bars of the opposite sign.
//
//  The Rust guard is i >= 2 but the conditions read diff[i-3] and
//  diff[i-4], which would underflow at i = 2..3; it never panics there
//  only because diff[0..2] are still 0.0 and fail the strict inequality
//  first. The first bar that can actually signal is i = 6 (diff[i-4]
//  is then a computed value), so signals are evaluated from i >= 6 —
//  identical output, no underflow.
// ---------------------------------------------------------------------------
BuySell heikin_ashi(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& open = df.open;
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    std::vector<double> diff(len, 0.0);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i >= 2) {
            const double cl = close[i];
            const double cl_1 = close[i - 1];
            const double cl_2 = close[i - 2];
            const double op = val_or(open[i], cl_1);
            const double op_1 = val_or(open[i - 1], cl_2);
            const double hi = val_or(high[i], cl);
            const double lo = val_or(low[i], cl);
            const double ah_open = (op_1 + cl_1) / 2.0;
            const double ah_close = (op + hi + lo + cl) / 4.0;
            diff[i] = ah_close - ah_open;
        }
        if (i >= 6) {
            if (diff[i] > 0.0 && diff[i - 1] < 0.0 && diff[i - 2] < 0.0 && diff[i - 3] < 0.0 &&
                diff[i - 4] < 0.0 && out.buy[i] == 0) {
                out.buy[i + 1] = 1;
            } else if (diff[i] < 0.0 && diff[i - 1] > 0.0 && diff[i - 2] > 0.0 &&
                       diff[i - 3] > 0.0 && diff[i - 4] > 0.0 && out.sell[i] == 0) {
                out.sell[i + 1] = -1;
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  inside_candle — bar i-2 sits inside bar i-1 (higher high, lower low),
//  and bar i breaks out of bar i-1's range in the close's direction.
// ---------------------------------------------------------------------------
BuySell inside_candle(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 3) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_2 = close[i - 2];
        const double hi = val_or(high[i], cl);
        const double hi_1 = val_or(high[i - 1], cl_1);
        const double hi_2 = val_or(high[i - 2], cl_2);
        const double lo = val_or(low[i], cl);
        const double lo_1 = val_or(low[i - 1], cl_1);
        const double lo_2 = val_or(low[i - 2], cl_2);

        if (hi_2 < hi_1 && lo_2 > lo_1 && cl > cl_1 && hi > hi_1 && lo > lo_1 &&
            out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        } else if (hi_2 < hi_1 && lo_2 > lo_1 && cl < cl_1 && hi < hi_1 && lo < lo_1 &&
                   out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  aroon_oscillator — Aroon(25) up above 80 with down below 20 = buy;
//  mirror = sell.
// ---------------------------------------------------------------------------
BuySell aroon_oscillator(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t lookback = 25;
    const auto ar = tech::aroon(df.close, df.high, df.low, lookback);
    const auto& up = ar.first;
    const auto& down = ar.second;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        if (up[i] > 80.0 && down[i] < 20.0 && out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        } else if (down[i] > 80.0 && up[i] < 20.0 && out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  adx_indicator — the smoothed ADX(14) crosses 50 with the DI lines on
//  the matching side: crossing up with DI+ ahead = buy, crossing down
//  with DI- ahead = sell.
// ---------------------------------------------------------------------------
BuySell adx_indicator(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t lookback = 14;
    const auto ad = tech::adx(df.close, df.high, df.low, lookback);
    const auto& di_plus = std::get<0>(ad);
    const auto& di_minus = std::get<1>(ad);
    const auto& smoothed_adx = std::get<3>(ad);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        if (smoothed_adx[i] > 50.0 && smoothed_adx[i - 1] < 50.0 &&
            di_plus[i] > di_minus[i] && out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        } else if (smoothed_adx[i] < 50.0 && smoothed_adx[i - 1] > 50.0 &&
                   di_plus[i] < di_minus[i] && out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  awesome_indicator — the Awesome Oscillator (SMA 5 vs 34 of the
//  high/low midpoint) rises three bars running = buy; falls three bars
//  running = sell. Registered as "awesome".
// ---------------------------------------------------------------------------
BuySell awesome_indicator(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t lookback_long = 34;
    const auto ao = tech::awesome_oscillator(df.high, df.low, lookback_long, 5);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback_long) continue;
        if (ao[i] > ao[i - 1] && ao[i - 1] > ao[i - 2] && ao[i - 2] > ao[i - 3] &&
            out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        } else if (ao[i] < ao[i - 1] && ao[i - 1] < ao[i - 2] && ao[i - 2] < ao[i - 3] &&
                   out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  donchian_indicator_inverse — close crosses the Donchian(20 + param)
//  median, mean-reversion flavour: a cross DOWN through the median is
//  the buy and a cross UP is the sell.
//
//  NAME SWAPPED 2026-11-16 (Roger's call): in the Rust this
//  implementation is named donchian_indicator and the breakout below
//  is named donchian_indicator_inverse — the names sat swapped
//  relative to the behaviour. The port exchanges them so each name
//  matches what the code does; the C++ names therefore diverge from
//  the Rust names until the same swap is made there.
//  tech::donchian's window ends at bar i - 1, which is why the
//  previous close is compared with med[i - 1].
// ---------------------------------------------------------------------------
BuySell donchian_indicator_inverse(const Frame& df, double param) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& close = df.close;

    const std::size_t lookback =
        20 + (param > 0.0 ? static_cast<std::size_t>(param) : 0);
    const auto dc = tech::donchian(df.high, df.low, lookback);
    const auto& med = std::get<2>(dc);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        if (cl_1 > med[i - 1] && cl < med[i] && out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        } else if (cl_1 < med[i - 1] && cl > med[i] && out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  macd_change — MACD line and signal line both positive and both
//  rising three bars running = buy; mirror = sell.
// ---------------------------------------------------------------------------
BuySell macd_change(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t long_ema = 26;
    const auto mac = tech::macd(df.close, long_ema, 12, 9);
    const auto& diff = mac.first;
    const auto& signal = mac.second;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < long_ema) continue;
        if (diff[i] > 0.0 && signal[i] > 0.0 && diff[i] > diff[i - 1] &&
            diff[i - 1] > diff[i - 2] && diff[i - 2] > diff[i - 3] &&
            signal[i] > signal[i - 1] && signal[i - 1] > signal[i - 2] &&
            signal[i - 2] > signal[i - 3] && out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        } else if (diff[i] < 0.0 && signal[i] < 0.0 && diff[i] < diff[i - 1] &&
                   diff[i - 1] < diff[i - 2] && diff[i - 2] < diff[i - 3] &&
                   signal[i] < signal[i - 1] && signal[i - 1] < signal[i - 2] &&
                   signal[i - 2] < signal[i - 3] && out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  squeeze_momentum — the squeeze flag (Bollinger(60, 10) inside
//  Keltner(60, 20)) turning off = buy; turning on = sell. The flag is
//  0.001 while squeezed and 0 otherwise, as tech::squeeze returns it.
// ---------------------------------------------------------------------------
BuySell squeeze_momentum(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t boll_lookback = 60;
    const auto ind = tech::squeeze(df.close, df.high, df.low, boll_lookback, 10.0, 60, 20);

    for (std::size_t i = 1; i + 1 < len; ++i) {
        if (i < boll_lookback) continue;
        if (ind[i] == 0.0 && ind[i - 1] > 0.0 && out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        } else if (ind[i] > 0.0 && ind[i - 1] == 0.0 && out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  vertical_horizontal_cross — the Vertical Horizontal Filter(60)
//  crosses its own SMA(60); signals start after bar 120.
// ---------------------------------------------------------------------------
BuySell vertical_horizontal_cross(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t lookback = 60;
    const auto vh = tech::vertical_horizontal_indicator(df.close, lookback);
    const auto ma = tech::sma(vh, lookback);
    const std::size_t lb = lookback * 2;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i <= lb) continue;
        const double v = vh[i];
        const double v_1 = vh[i - 1];
        const double m = ma[i];
        const double m_1 = ma[i - 1];
        if (v > m && v_1 < m_1 && out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        } else if (v < m && v_1 > m_1 && out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  trend_intensity_ind — TII(20) leaving zero = buy; TII falling two
//  bars running = sell. (Asymmetric as written: the buy keys on the
//  exact 0 the indicator takes when no bar in the window is positive.)
// ---------------------------------------------------------------------------
BuySell trend_intensity_ind(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t lookback = 20;
    const auto tii = tech::trend_intensity_indicator(df.close, lookback);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        if (tii[i] > 0.0 && tii[i - 1] == 0.0 && out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        } else if (tii[i] < tii[i - 1] && tii[i - 1] < tii[i - 2] && out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  tf1_ma — the low dips into the SMA(100) high/low band after sitting
//  above the high band = buy; mirror on the high = sell. As written,
//  the lagged lows/highs are compared against the CURRENT bar's MAs,
//  and there are no signal guards.
// ---------------------------------------------------------------------------
BuySell tf1_ma(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    const std::size_t lookback = 100;
    const auto ma_high = tech::sma(high, lookback);
    const auto ma_low = tech::sma(low, lookback);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_10 = close[i - 10];
        const double hi = val_or(high[i], cl);
        const double hi_1 = val_or(high[i - 1], cl_1);
        const double hi_10 = val_or(high[i - 10], cl_10);
        const double lo = val_or(low[i], cl);
        const double lo_1 = val_or(low[i - 1], cl_1);
        const double lo_10 = val_or(low[i - 10], cl_10);

        if (lo > ma_low[i] && lo < ma_high[i] && lo_1 > ma_high[i] && lo_10 > ma_high[i]) {
            out.buy[i + 1] = 1;
        } else if (hi < ma_high[i] && hi > ma_low[i] && hi_1 < ma_low[i] &&
                   hi_10 < ma_low[i]) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  tf2_ma — SMA(50) / SMA(100) cross. No signal guards, as written.
// ---------------------------------------------------------------------------
BuySell tf2_ma(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const auto ma_long = tech::sma(df.close, 100);
    const auto ma_short = tech::sma(df.close, 50);

    for (std::size_t i = 1; i + 1 < len; ++i) {
        if (i <= 100) continue;
        if (ma_short[i] > ma_long[i] && ma_short[i - 1] < ma_long[i - 1]) {
            out.buy[i + 1] = 1;
        } else if (ma_short[i] < ma_long[i] && ma_short[i - 1] > ma_long[i - 1]) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  rsi_level — level strategy, signalled on EVERY bar the level holds
//  (no cross, no guard, as written): buy while RSI(20) < param, sell
//  while RSI(20) > 100 - param. Registered as rsi_level_15 .. _35.
// ---------------------------------------------------------------------------
BuySell rsi_level(const Frame& df, double param) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const auto r = tech::rsi(df.close, 20);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 21) continue;
        if (r[i] < param) {
            out.buy[i + 1] = 1;
        } else if (r[i] > 100.0 - param) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  tf3_rsi_ma — Connors-style: close above SMA(50) with RSI(2) under 5
//  = buy; close below with RSI(2) over 95 = sell. Level-signalled on
//  every qualifying bar, as written. (The guard is 21 as in the Rust
//  code; the SMA(50) is NaN before bar 49 and fails the comparisons.)
// ---------------------------------------------------------------------------
BuySell tf3_rsi_ma(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& close = df.close;

    const auto ma = tech::sma(close, 50);
    const auto r = tech::rsi(close, 2);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 21) continue;
        const double cl = close[i];
        if (cl > ma[i] && r[i] < 5.0) {
            out.buy[i + 1] = 1;
        } else if (cl < ma[i] && r[i] > 95.0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  tf4_macd — the MACD(12,26,9) signal line crosses zero.
// ---------------------------------------------------------------------------
BuySell tf4_macd(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t lookback = 26;
    const auto mac = tech::macd(df.close, lookback, 12, 9);
    const auto& signal = mac.second;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        if (signal[i] > 0.0 && signal[i - 1] < 0.0) {
            out.buy[i + 1] = 1;
        } else if (signal[i] < 0.0 && signal[i - 1] > 0.0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  tf5_ma_slope — the 20-bar slope of SMA(20) flips sign.
// ---------------------------------------------------------------------------
BuySell tf5_ma_slope(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t lookback_ma = 20;
    const auto ma = tech::sma(df.close, lookback_ma);
    const double lb = static_cast<double>(lookback_ma);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback_ma + 1) continue;
        const double ma_slope = (ma[i] - ma[i - lookback_ma]) / lb;
        const double ma_slope_1 = (ma[i - 1] - ma[i - lookback_ma - 1]) / lb;
        if (ma_slope > 0.0 && ma_slope_1 < 0.0) {
            out.buy[i + 1] = 1;
        } else if (ma_slope < 0.0 && ma_slope_1 > 0.0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  tf9_tii — TII(14) crosses up through 60 with close above SMA(100)
//  = buy; crosses down through 40 with close below = sell.
// ---------------------------------------------------------------------------
BuySell tf9_tii(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& close = df.close;

    const std::size_t lookback_ma = 100;
    const auto ma = tech::sma(close, lookback_ma);
    const auto tii = tech::trend_intensity_indicator(close, 14);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback_ma) continue;
        const double cl = close[i];
        if (tii[i] > 60.0 && tii[i - 1] < 60.0 && cl > ma[i]) {
            out.buy[i + 1] = 1;
        } else if (tii[i] < 40.0 && tii[i - 1] > 40.0 && cl < ma[i]) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  tf10_ma — the current low undercuts the lows 5 and 13 bars back but
//  holds above the low 21 bars back, with the close rising = buy;
//  mirror on the highs = sell. (Same shape as the commented-out tf8_ma
//  and alpha2 in the Rust file.)
// ---------------------------------------------------------------------------
BuySell tf10_ma(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < 21) continue;
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double cl_5 = close[i - 5];
        const double cl_13 = close[i - 13];
        const double cl_21 = close[i - 21];
        const double hi = val_or(high[i], cl);
        const double hi_5 = val_or(high[i - 5], cl_5);
        const double hi_13 = val_or(high[i - 13], cl_13);
        const double hi_21 = val_or(high[i - 21], cl_21);
        const double lo = val_or(low[i], cl);
        const double lo_5 = val_or(low[i - 5], cl_5);
        const double lo_13 = val_or(low[i - 13], cl_13);
        const double lo_21 = val_or(low[i - 21], cl_21);

        if (lo < lo_5 && lo < lo_13 && lo > lo_21 && cl > cl_1 && out.buy[i] == 0) {
            out.buy[i + 1] = 1;
        } else if (hi > hi_5 && hi > hi_13 && hi < hi_21 && cl < cl_1 &&
                   out.sell[i] == 0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  tf11_rsi_neutrality — RSI(21) pushes through 50 + 7 after three bars
//  below 50 = buy; mirror through 50 - 7 = sell.
// ---------------------------------------------------------------------------
BuySell tf11_rsi_neutrality(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t lookback = 21;
    const double confirmation = 7.0;
    const auto r = tech::rsi(df.close, lookback);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback) continue;
        if (r[i] > 50.0 + confirmation && r[i - 1] > 50.0 && r[i - 2] < 50.0 &&
            r[i - 3] < 50.0 && r[i - 4] < 50.0) {
            out.buy[i + 1] = 1;
        } else if (r[i] < 50.0 - confirmation && r[i - 1] < 50.0 && r[i - 2] > 50.0 &&
                   r[i - 3] > 50.0 && r[i - 4] > 50.0) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
//  tf14_catapult — RVI (RSI(21) of the 21-bar volatility) drops below
//  30 after five bars above it, with RSI(14) and the close on the
//  matching side of 50 / SMA(200). Both branches key on the same RVI
//  drop, as written.
// ---------------------------------------------------------------------------
BuySell tf14_catapult(const Frame& df, double /*param*/) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};
    const auto& close = df.close;

    const std::size_t lookback_rvi = 21;
    const std::size_t lookback_ma = 200;
    const auto rsi_value = tech::rsi(close, 14);
    const auto ma = tech::sma(close, lookback_ma);
    const auto vol = tech::volatility(close, lookback_rvi);
    const auto rvi = tech::rsi(vol, lookback_rvi);

    for (std::size_t i = 0; i + 1 < len; ++i) {
        if (i < lookback_ma) continue;
        const double cl = close[i];
        const bool rvi_drop = rvi[i] < 30.0 && rvi[i - 1] > 30.0 && rvi[i - 2] > 30.0 &&
                              rvi[i - 3] > 30.0 && rvi[i - 4] > 30.0 && rvi[i - 5] > 30.0;
        if (rvi_drop && rsi_value[i] > 50.0 && cl > ma[i]) {
            out.buy[i + 1] = 1;
        } else if (rvi_drop && rsi_value[i] < 50.0 && cl < ma[i]) {
            out.sell[i + 1] = -1;
        }
    }
    return out;
}
