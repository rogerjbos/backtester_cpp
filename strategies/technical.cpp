// ============================================================================
//  strategies/technical.cpp — the technical-indicator helper library.
//  (Counterpart of the Rust src/signals/technical.rs.) See technical.h for
//  the conventions and the two corrections (sma/volatility warmup, the
//  VAMA seed). Only the active Rust functions are ported; the commented-
//  out ones in the source (kama, fma, fractal_adaptive_ma, lwma, hull_ma,
//  elder_impulse, normalized_index, trix) are not.
// ============================================================================


#include "technical.h"

#include <algorithm>
#include <cmath>

#include "backtester.h"  // NAN_D

namespace tech {
namespace {

// Window statistics over s[first..last], skipping NaN bars (the polars
// convention). An all-missing window yields NaN.
double window_mean(const std::vector<double>& s, std::size_t first, std::size_t last) {
    double sum = 0.0;
    std::size_t n = 0;
    for (std::size_t k = first; k <= last; ++k) {
        if (!std::isnan(s[k])) { sum += s[k]; ++n; }
    }
    return n > 0 ? sum / static_cast<double>(n) : NAN_D;
}

double window_min(const std::vector<double>& s, std::size_t first, std::size_t last) {
    double m = NAN_D;
    for (std::size_t k = first; k <= last; ++k)
        if (!std::isnan(s[k]) && (std::isnan(m) || s[k] < m)) m = s[k];
    return m;
}

double window_max(const std::vector<double>& s, std::size_t first, std::size_t last) {
    double m = NAN_D;
    for (std::size_t k = first; k <= last; ++k)
        if (!std::isnan(s[k]) && (std::isnan(m) || s[k] > m)) m = s[k];
    return m;
}

// Population standard deviation (ddof = 0), skipping NaN bars.
double window_std_pop(const std::vector<double>& s, std::size_t first, std::size_t last) {
    const double mean = window_mean(s, first, last);
    if (std::isnan(mean)) return NAN_D;
    double sq = 0.0;
    std::size_t n = 0;
    for (std::size_t k = first; k <= last; ++k) {
        if (!std::isnan(s[k])) { sq += (s[k] - mean) * (s[k] - mean); ++n; }
    }
    return std::sqrt(sq / static_cast<double>(n));
}

double window_sum(const std::vector<double>& s, std::size_t first, std::size_t last) {
    double sum = 0.0;
    for (std::size_t k = first; k <= last; ++k)
        if (!std::isnan(s[k])) sum += s[k];
    return sum;
}

// Rust's f64::max: if one operand is NaN, the other is returned.
double rust_fmax(double a, double b) {
    if (std::isnan(a)) return b;
    if (std::isnan(b)) return a;
    return a > b ? a : b;
}

}  // namespace

// Daily percentage returns of the close; NaN where either close is
// missing or the previous close is not positive.
std::vector<double> pct_returns(const std::vector<double>& close) {
    const std::size_t n = close.size();
    std::vector<double> r(n, std::numeric_limits<double>::quiet_NaN());
    for (std::size_t i = 1; i < n; ++i) {
        if (std::isfinite(close[i]) && std::isfinite(close[i - 1]) &&
            close[i - 1] > 0.0)
            r[i] = close[i] / close[i - 1] - 1.0;
    }
    return r;
}

// Rolling SAMPLE standard deviation (n - 1 denominator — pandas'
// rolling().std(), which the Python model uses) of the `window`
// returns ending at each bar. NaN until a full window of valid
// returns exists, and NaN wherever the window contains a NaN: the
// same warm-up behaviour as the Python rolling windows.
std::vector<double> rolling_std(const std::vector<double>& r,
                                std::size_t window) {
    const std::size_t n = r.size();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    std::vector<double> out(n, nan);
    if (window < 2 || n < window) return out;
    for (std::size_t i = window - 1; i < n; ++i) {
        double mean = 0.0;
        bool ok = true;
        for (std::size_t j = i + 1 - window; j <= i; ++j) {
            if (!std::isfinite(r[j])) { ok = false; break; }
            mean += r[j];
        }
        if (!ok) continue;
        mean /= static_cast<double>(window);
        double ss = 0.0;
        for (std::size_t j = i + 1 - window; j <= i; ++j) {
            const double d = r[j] - mean;
            ss += d * d;
        }
        out[i] = std::sqrt(ss / static_cast<double>(window - 1));
    }
    return out;
}

// Median of the valid values in v[lo, hi] (inclusive), or NaN when
// fewer than min_count valid values are present. Even counts average
// the two middle values, as pandas' median does.
double window_median(const std::vector<double>& v, std::size_t lo,
                     std::size_t hi, std::size_t min_count,
                     std::vector<double>& scratch) {
    scratch.clear();
    for (std::size_t i = lo; i <= hi; ++i)
        if (std::isfinite(v[i])) scratch.push_back(v[i]);
    if (scratch.size() < min_count)
        return std::numeric_limits<double>::quiet_NaN();
    const std::size_t mid = scratch.size() / 2;
    std::nth_element(scratch.begin(), scratch.begin() + mid, scratch.end());
    const double upper = scratch[mid];
    if (scratch.size() % 2 == 1) return upper;
    const double lower =
        *std::max_element(scratch.begin(), scratch.begin() + mid);
    return 0.5 * (lower + upper);
}

std::vector<double> sma(const std::vector<double>& s, std::size_t lookback) {
    const std::size_t len = s.size();
    std::vector<double> out(len, NAN_D);
    if (lookback == 0) return out;
    // First valid value at index lookback - 1 (the first full window);
    // the Rust loop starts at lookback — corrected, see technical.h.
    for (std::size_t i = lookback - 1; i < len; ++i)
        out[i] = window_mean(s, i - lookback + 1, i);
    return out;
}

std::vector<double> ema(const std::vector<double>& s, double alpha, std::size_t lookback) {
    const std::size_t len = s.size();
    const double a = alpha / static_cast<double>(lookback + 1);
    const double beta = 1.0 - a;
    std::vector<double> out = sma(s, lookback);
    // lb = one past the last NaN of the seed, exactly as the Rust scan.
    std::size_t lb = 0;
    for (std::size_t i = 0; i < len; ++i)
        if (std::isnan(out[i])) lb = i + 1;
    if (lb + 1 < len) {
        out[lb + 1] = s[lb + 1] * a + out[lb] * beta;
        for (std::size_t i = lb + 2; i < len; ++i) out[i] = s[i] * a + out[i - 1] * beta;
    }
    return out;
}

std::vector<double> smoothed_ma(const std::vector<double>& s, double alpha,
                                std::size_t lookback) {
    const std::size_t len = s.size();
    if (lookback == 0) return std::vector<double>(len, NAN_D);
    const std::size_t lb = 2 * lookback - 1;  // the internal lookback, as in Rust
    const double a = alpha / static_cast<double>(lb + 1);
    const double beta = 1.0 - a;
    std::vector<double> out = sma(s, lb);
    // Hard-coded seed indices, as in the Rust version: out[lb] stays the
    // SMA value and smoothing starts at lb + 1. (With the corrected sma,
    // out[lb - 1] is also a valid SMA value; the seeded path from lb on
    // is numerically identical to the Rust version.)
    if (lb + 1 < len) {
        out[lb + 1] = s[lb + 1] * a + out[lb] * beta;
        for (std::size_t i = lb + 2; i < len; ++i) out[i] = s[i] * a + out[i - 1] * beta;
    }
    return out;
}

std::vector<double> volatility(const std::vector<double>& s, std::size_t lookback) {
    const std::size_t len = s.size();
    std::vector<double> out(len, NAN_D);
    if (lookback == 0) return out;
    for (std::size_t i = lookback - 1; i < len; ++i)
        out[i] = window_std_pop(s, i - lookback + 1, i);
    return out;
}

std::vector<double> volatility_adjusted_moving_average(
    const std::vector<double>& s, std::size_t lookback_volatility_short,
    std::size_t lookback_volatility_long) {
    const std::size_t len = s.size();
    // Safety check, as in Rust: too short -> all zeroes.
    if (len < 2 || len <= lookback_volatility_long) return std::vector<double>(len, 0.0);

    std::vector<double> out(len, 0.0);
    std::vector<double> alpha(len, 0.0);
    const std::vector<double> vol_short = volatility(s, lookback_volatility_short);
    const std::vector<double> vol_long = volatility(s, lookback_volatility_long);

    for (std::size_t i = lookback_volatility_long; i < len; ++i)
        alpha[i] = 0.2 * (vol_short[i] / vol_long[i]);

    // First value, then the rest. CORRECTED: the Rust loop restarts at
    // i = 1 and overwrites this seed from out[0] = 0.0; starting at 2
    // keeps the seed live (see technical.h).
    out[1] = alpha[1] * s[1] + (1.0 - alpha[1]) * s[0];
    for (std::size_t i = 2; i < len; ++i)
        out[i] = alpha[i] * s[i] + (1.0 - alpha[i]) * out[i - 1];
    return out;
}

std::pair<std::vector<double>, std::vector<double>> macd(const std::vector<double>& s,
                                                         std::size_t long_ema,
                                                         std::size_t short_ema,
                                                         std::size_t signal_ema) {
    const std::size_t len = s.size();
    std::vector<double> diff(len, 0.0);
    const std::vector<double> l_ema = ema(s, 2.0, long_ema);
    const std::vector<double> s_ema = ema(s, 2.0, short_ema);
    for (std::size_t i = long_ema; i < len; ++i) diff[i] = s_ema[i] - l_ema[i];
    const std::vector<double> signal = ema(diff, 2.0, signal_ema);
    return {diff, signal};
}

std::vector<double> atr(const std::vector<double>& close, const std::vector<double>& high,
                        const std::vector<double>& low, std::size_t lookback) {
    const std::size_t len = close.size();
    std::vector<double> out(len, 0.0);
    for (std::size_t i = lookback; i < len; ++i) {
        const double cl = close[i];
        const double hi = std::isnan(high[i]) ? cl : high[i];
        const double lo = std::isnan(low[i]) ? cl : low[i];
        // As written in Rust: v2 / v3 use the CURRENT close, so the max
        // is normally just hi - lo. (atr_ema uses the previous close.)
        const double v1 = hi - lo;
        const double v2 = std::abs(hi - cl);
        const double v3 = std::abs(lo - cl);
        double m = v1;
        if (v2 > m) m = v2;
        if (v3 > m) m = v3;
        out[i] = m;
    }
    return smoothed_ma(out, 2.0, lookback);
}

std::vector<double> atr_ema(const std::vector<double>& close, const std::vector<double>& high,
                            const std::vector<double>& low, std::size_t lookback) {
    const std::size_t len = close.size();
    std::vector<double> out(len, 0.0);
    for (std::size_t i = lookback; i < len; ++i) {
        const double cl = close[i];
        const double cl_1 = close[i - 1];
        const double hi = std::isnan(high[i]) ? cl : high[i];
        const double lo = std::isnan(low[i]) ? cl : low[i];
        const double v1 = hi - lo;
        const double v2 = std::abs(hi - cl_1);
        const double v3 = std::abs(lo - cl_1);
        out[i] = rust_fmax(v3, rust_fmax(v1, v2));
    }
    if (lookback == 0) return out;
    return ema(out, 2.0, 2 * lookback - 1);
}

std::vector<double> rsi(const std::vector<double>& close, std::size_t lookback) {
    const std::size_t len = close.size();
    std::vector<double> diff(len, NAN_D);
    std::vector<double> pos(len, 0.0), neg(len, 0.0);
    std::vector<double> out(len, 0.0);
    for (std::size_t i = 1; i < len; ++i) diff[i] = close[i] - close[i - 1];
    for (std::size_t i = 1; i < len; ++i) {
        if (diff[i] > 0.0) pos[i] = diff[i];
        else if (diff[i] < 0.0) neg[i] = std::abs(diff[i]);
    }
    const std::vector<double> pos_s = smoothed_ma(pos, 2.0, lookback);
    const std::vector<double> neg_s = smoothed_ma(neg, 2.0, lookback);
    for (std::size_t i = 1; i < len; ++i)
        out[i] = 100.0 - (100.0 / (1.0 + pos_s[i] / neg_s[i]));
    return out;
}

std::tuple<std::vector<double>, std::vector<double>, std::vector<double>>
stochastic_oscillator(const std::vector<double>& close, const std::vector<double>& high,
                      const std::vector<double>& low, std::size_t lookback, bool slowing,
                      bool smoothing, std::size_t slowing_period,
                      std::size_t smoothing_period) {
    const std::size_t len = close.size();
    std::vector<double> out(len, NAN_D);
    std::vector<double> stoch(len, NAN_D);
    std::vector<double> signal(len, NAN_D);
    if (lookback > 0) {
        for (std::size_t i = lookback; i < len; ++i) {
            const double min_low = window_min(low, i - lookback + 1, i);
            const double max_high = window_max(high, i - lookback + 1, i);
            out[i] = ((close[i] - min_low) / (max_high - min_low)) * 100.0;
        }
    }
    if (slowing && !smoothing) {
        stoch = sma(out, slowing_period);
    }
    if (smoothing && !slowing) {
        stoch = sma(out, smoothing_period);
    }
    if (smoothing && slowing) {
        stoch = sma(out, slowing_period);
        signal = sma(stoch, smoothing_period);
    }
    return {out, stoch, signal};
}

std::pair<std::vector<double>, std::vector<double>> bollinger_bands(
    const std::vector<double>& close, std::size_t lookback, double standard_deviation) {
    const std::size_t len = close.size();
    std::vector<double> upper(len, NAN_D), lower(len, NAN_D);
    const std::vector<double> ma = sma(close, lookback);
    const std::vector<double> vol = volatility(close, lookback);
    for (std::size_t i = lookback; i < len; ++i) {
        upper[i] = ma[i] + standard_deviation * vol[i];
        lower[i] = ma[i] - standard_deviation * vol[i];
    }
    return {upper, lower};
}

std::pair<std::vector<double>, std::vector<double>> augmented_bollinger_bands(
    const std::vector<double>& high, const std::vector<double>& low, std::size_t lookback,
    double standard_deviation) {
    const std::size_t len = high.size();
    std::vector<double> upper(len, NAN_D), lower(len, NAN_D);
    const std::vector<double> ema_high = ema(high, 2.0, lookback);
    const std::vector<double> ema_low = ema(low, 2.0, lookback);
    const std::vector<double> vol_high = volatility(high, lookback);
    const std::vector<double> vol_low = volatility(low, lookback);
    for (std::size_t i = lookback; i < len; ++i) {
        upper[i] = ema_high[i] + standard_deviation * vol_high[i];
        lower[i] = ema_low[i] - standard_deviation * vol_low[i];
    }
    return {upper, lower};
}

std::tuple<std::vector<double>, std::vector<double>, std::vector<double>>
k_volatility_band(const std::vector<double>& close, const std::vector<double>& high,
                  const std::vector<double>& low, std::size_t lookback, double multiplier) {
    const std::size_t len = close.size();
    std::vector<double> upper(len, NAN_D), lower(len, NAN_D), middle(len, NAN_D);
    const std::vector<double> vol = volatility(close, lookback);
    if (lookback > 0) {
        for (std::size_t i = lookback; i < len; ++i) {
            const double min_low = window_min(low, i - lookback + 1, i);
            const double max_high = window_max(high, i - lookback + 1, i);
            const double mid = (min_low + max_high) / 2.0;
            upper[i] = mid + multiplier * vol[i];
            lower[i] = mid - multiplier * vol[i];
            middle[i] = (upper[i] + lower[i]) / 2.0;
        }
    }
    return {upper, lower, middle};
}

std::vector<double> rsi_atr(const std::vector<double>& close, const std::vector<double>& high,
                            const std::vector<double>& low, std::size_t lookback_rsi,
                            std::size_t lookback_atr, std::size_t lookback_rsi_atr) {
    const std::size_t len = close.size();
    const std::vector<double> out_rsi = rsi(close, lookback_rsi);
    const std::vector<double> out_atr = atr(close, high, low, lookback_atr);
    std::vector<double> ratio(len, 0.0);
    for (std::size_t i = 0; i < len; ++i) {
        const double v = out_rsi[i] / out_atr[i];
        ratio[i] = std::isinf(v) ? 0.0 : v;  // infinities become 0, as in Rust
    }
    return rsi(ratio, lookback_rsi_atr);
}

std::vector<double> trend_intensity_indicator(const std::vector<double>& close,
                                              std::size_t lookback) {
    const std::size_t len = close.size();
    std::vector<double> out(len, NAN_D);
    const std::vector<double> ma = sma(close, lookback);
    std::vector<double> diff(len, NAN_D);
    for (std::size_t i = 0; i < len; ++i) diff[i] = close[i] - ma[i];
    if (lookback > 0) {
        for (std::size_t i = lookback; i < len; ++i) {
            std::size_t pos = 0, neg = 0;
            for (std::size_t k = i - lookback + 1; k <= i; ++k) {
                if (diff[k] > 0.0) ++pos;
                else if (diff[k] < 0.0) ++neg;
            }
            const double tot = static_cast<double>(pos + neg);
            out[i] = tot == 0.0 ? NAN_D : static_cast<double>(pos) / tot * 100.0;
        }
    }
    return out;
}

std::pair<std::vector<double>, std::vector<double>> aroon(const std::vector<double>& /*close*/,
                                                          const std::vector<double>& high,
                                                          const std::vector<double>& low,
                                                          std::size_t lookback) {
    const std::size_t len = high.size();
    std::vector<double> aroon_up(len, NAN_D), aroon_down(len, NAN_D);
    if (lookback == 0) return {aroon_up, aroon_down};
    // As in Rust: the min/max window is bars i-lookback .. i-1 (it ends
    // at i - 1), the up search runs j = i-lookback ..= i, and the down
    // search runs k = i-lookback ..= i-1; first match wins.
    for (std::size_t i = lookback + 1; i < len; ++i) {
        if (std::isnan(low[i])) continue;  // Rust: l.get(i).is_some()
        const double min_low = window_min(low, i - lookback, i - 1);
        const double max_high = window_max(high, i - lookback, i - 1);
        for (std::size_t j = i - lookback; j <= i; ++j) {
            if (high[j] == max_high) {
                aroon_up[i] = 100.0 * static_cast<double>(lookback - (i - j)) /
                              static_cast<double>(lookback);
                break;
            }
        }
        for (std::size_t k = i - lookback; k <= i - 1; ++k) {
            if (low[k] == min_low) {
                aroon_down[i] = 100.0 * static_cast<double>(lookback - (i - k)) /
                                static_cast<double>(lookback);
                break;
            }
        }
    }
    return {aroon_up, aroon_down};
}

std::tuple<std::vector<double>, std::vector<double>, std::vector<double>,
           std::vector<double>>
adx(const std::vector<double>& close, const std::vector<double>& high,
    const std::vector<double>& low, std::size_t lookback) {
    const std::size_t len = close.size();
    std::vector<double> adx_p(len, 0.0), adx_m(len, 0.0), adx_v(len, 0.0);
    const std::size_t lb = lookback > 0 ? 2 * lookback - 1 : 0;

    for (std::size_t i = 2; i < len; ++i) {
        const double up = high[i] - high[i - 1];
        const double down = low[i - 1] - low[i];
        if (up > down) adx_p[i] = up;
        if (up < down) adx_m[i] = down;
    }
    std::vector<double> di_plus = ema(adx_p, 2.0, lb);
    std::vector<double> di_minus = ema(adx_m, 2.0, lb);

    // The Rust source computes atr() here but its workaround
    // (`let atr2 = 1.; if atr[i] > 0. { let _atr2 = atr[i]; }`) shadows
    // and discards it, so atr2 is always 1.0 and the DIs are NOT divided
    // by ATR. Ported as written: no division.
    for (std::size_t i = lb; i < len; ++i)
        adx_v[i] = std::abs(di_plus[i] - di_minus[i]) / std::abs(di_plus[i] + di_minus[i]) * 100.0;
    const std::vector<double> smoothed_adx = ema(adx_v, 2.0, lb);
    return {di_plus, di_minus, adx_v, smoothed_adx};
}

std::vector<double> awesome_oscillator(const std::vector<double>& high,
                                       const std::vector<double>& low,
                                       std::size_t lookback_long, std::size_t lookback_short) {
    const std::size_t len = high.size();
    std::vector<double> mid(len, NAN_D), out(len, 0.0);
    for (std::size_t i = 1; i < len; ++i) mid[i] = (low[i] + high[i]) / 2.0;
    const std::vector<double> short_ma = sma(mid, lookback_short);
    const std::vector<double> long_ma = sma(mid, lookback_long);
    for (std::size_t i = lookback_long; i < len; ++i) out[i] = short_ma[i] - long_ma[i];
    return out;
}

std::tuple<std::vector<double>, std::vector<double>, std::vector<double>> donchian(
    const std::vector<double>& high, const std::vector<double>& low, std::size_t lookback) {
    const std::size_t len = high.size();
    std::vector<double> dlow(len, 0.0), dhigh(len, 0.0), dmedian(len, 0.0);
    if (lookback > 0) {
        // As in Rust: the window is bars i-lookback .. i-1 (ends at i-1).
        for (std::size_t i = lookback; i < len; ++i) {
            dlow[i] = window_min(low, i - lookback, i - 1);
            dhigh[i] = window_max(high, i - lookback, i - 1);
            dmedian[i] = (dlow[i] + dhigh[i]) / 2.0;
        }
    }
    return {dlow, dhigh, dmedian};
}

std::pair<std::vector<double>, std::vector<double>> keltner_channel(
    const std::vector<double>& close, const std::vector<double>& high,
    const std::vector<double>& low, std::size_t ma_lookback, std::size_t atr_lookback,
    std::size_t multiplier) {
    const std::size_t len = close.size();
    std::vector<double> upper(len, NAN_D), lower(len, NAN_D);
    const std::vector<double> ema_v = ema(close, 2.0, ma_lookback);
    const std::vector<double> atr_v = atr_ema(close, high, low, atr_lookback);
    const double mult = static_cast<double>(multiplier);
    for (std::size_t i = ma_lookback; i < len; ++i) {
        upper[i] = ema_v[i] + atr_v[i] * mult;
        lower[i] = ema_v[i] - atr_v[i] * mult;
    }
    return {upper, lower};
}

std::vector<double> squeeze(const std::vector<double>& close, const std::vector<double>& high,
                            const std::vector<double>& low, std::size_t boll_lookback,
                            double boll_vol, std::size_t kelt_lookback,
                            std::size_t multiplier) {
    const std::size_t len = close.size();
    std::vector<double> out(len, 0.0);
    const auto [upper_bbands, lower_bbands] = bollinger_bands(close, boll_lookback, boll_vol);
    const auto [upper_keltner, lower_keltner] =
        keltner_channel(close, high, low, kelt_lookback, kelt_lookback, multiplier);
    // The Rust version also computes a Donchian-midpoint momentum delta
    // and its SMA at this point, then discards both; only the squeeze
    // flags below are returned, here as there.
    for (std::size_t i = boll_lookback; i < len; ++i) {
        if (upper_bbands[i] < upper_keltner[i] && lower_bbands[i] > lower_keltner[i])
            out[i] = 0.001;
    }
    return out;
}

std::vector<double> supertrend(const std::vector<double>& close, const std::vector<double>& high,
                               const std::vector<double>& low, std::size_t lookback,
                               double multiplier) {
    const std::size_t len = close.size();
    std::vector<double> out(len, NAN_D);
    std::vector<double> basic_upper(len, 0.0), lower_upper(len, 0.0);
    std::vector<double> final_upper(len, 0.0), final_lower(len, 0.0);
    const std::vector<double> atr_v = atr_ema(close, high, low, lookback);
    if (lookback == 0) return out;
    const std::size_t l2 = 2 * lookback - 1;

    for (std::size_t i = l2; i < len; ++i) {
        const double cl = close[i];
        const double lo = std::isnan(low[i]) ? cl : low[i];
        const double hi = std::isnan(high[i]) ? cl : high[i];
        const double mid = (lo + hi) / 2.0;
        basic_upper[i] = mid + multiplier * atr_v[i];
        lower_upper[i] = mid - multiplier * atr_v[i];
    }
    for (std::size_t i = l2; i < len; ++i) {
        if (i == l2) {
            final_upper[i] = 0.0;
        } else if (basic_upper[i] < final_upper[i - 1] || close[i - 1] > final_upper[i - 1]) {
            final_upper[i] = basic_upper[i];
        } else {
            final_upper[i] = final_upper[i - 1];
        }
    }
    for (std::size_t i = l2; i < len; ++i) {
        if (i == l2) {
            final_lower[i] = 0.0;
        } else if (lower_upper[i] > final_lower[i - 1] || close[i - 1] < final_lower[i - 1]) {
            final_lower[i] = lower_upper[i];
        } else {
            final_lower[i] = final_lower[i - 1];
        }
    }
    for (std::size_t i = l2; i < len; ++i) {
        if (i == l2) {
            out[i] = 0.0;
        } else if (out[i - 1] == final_upper[i - 1] && close[i] <= final_upper[i]) {
            out[i] = final_upper[i];
        } else if (out[i - 1] == final_upper[i - 1] && close[i] > final_upper[i]) {
            out[i] = final_lower[i];
        } else if (out[i - 1] == final_lower[i - 1] && close[i] >= final_lower[i]) {
            out[i] = final_lower[i];
        } else if (out[i - 1] == final_lower[i - 1] && close[i] < final_lower[i]) {
            out[i] = final_upper[i];
        }
    }
    return out;
}

std::vector<double> vertical_horizontal_indicator(const std::vector<double>& close,
                                                  std::size_t lookback) {
    const std::size_t len = close.size();
    std::vector<double> chg(len, NAN_D), cum(len, NAN_D), out(len, NAN_D);
    if (lookback == 0) return out;
    for (std::size_t i = lookback; i < len; ++i) chg[i] = std::abs(close[i] - close[i - 1]);
    for (std::size_t i = lookback; i < len; ++i)
        cum[i] = window_sum(chg, i - lookback + 1, i);
    for (std::size_t i = lookback; i < len; ++i) {
        const double min_close = window_min(close, i - lookback + 1, i);
        const double max_close = window_max(close, i - lookback + 1, i);
        out[i] = (max_close - min_close) / cum[i];
    }
    return out;
}

std::tuple<std::vector<double>, std::vector<double>, std::vector<double>,
           std::vector<double>>
ichimoku(const std::vector<double>& /*close*/, const std::vector<double>& high,
         const std::vector<double>& low, std::size_t kijun_lookback,
         std::size_t tenkan_lookback, std::size_t /*chikou_lookback*/,
         std::size_t senkou_span_projection, std::size_t senkou_span_b_lookback) {
    const std::size_t len = high.size();
    std::vector<double> kijun(len, NAN_D), tenkan(len, NAN_D);
    std::vector<double> senkou_span_a(len, NAN_D), senkou_span_b(len, NAN_D);

    if (kijun_lookback > 0) {
        for (std::size_t i = kijun_lookback; i < len; ++i) {
            const double min_low = window_min(low, i - kijun_lookback + 1, i);
            const double max_high = window_max(high, i - kijun_lookback + 1, i);
            kijun[i] = (min_low + max_high) / 2.0;
        }
    }
    if (tenkan_lookback > 0) {
        for (std::size_t i = tenkan_lookback; i < len; ++i) {
            const double min_low = window_min(low, i - tenkan_lookback + 1, i);
            const double max_high = window_max(high, i - tenkan_lookback + 1, i);
            tenkan[i] = (min_low + max_high) / 2.0;
        }
    }
    // Span A: (kijun + tenkan) / 2, plotted senkou_span_projection bars
    // ahead — stored at the bar where it is plotted, as in Rust.
    for (std::size_t i = kijun_lookback; i + senkou_span_projection < len; ++i)
        senkou_span_a[i + senkou_span_projection] = (kijun[i] + tenkan[i]) / 2.0;
    // Span B: midpoint of the senkou_span_b window, plotted ahead.
    if (senkou_span_b_lookback > 0) {
        for (std::size_t i = senkou_span_b_lookback; i + senkou_span_projection < len; ++i) {
            const double min_low = window_min(low, i - senkou_span_b_lookback + 1, i);
            const double max_high = window_max(high, i - senkou_span_b_lookback + 1, i);
            senkou_span_b[i + senkou_span_projection] = (min_low + max_high) / 2.0;
        }
    }
    return {kijun, tenkan, senkou_span_a, senkou_span_b};
}

std::vector<double> countdown_indicator(const std::vector<double>& open,
                                        const std::vector<double>& high,
                                        const std::vector<double>& low,
                                        const std::vector<double>& close, std::size_t lookback,
                                        std::size_t ma_lookback) {
    const std::size_t len = high.size();
    std::vector<double> out(len, NAN_D);
    std::vector<double> upside_pressure(len, 0.0), downside_pressure(len, 0.0);
    for (std::size_t i = 1; i < len; ++i) {
        if (close[i] > open[i]) upside_pressure[i] += 1.0;
        if (high[i] > high[i - 1]) upside_pressure[i] += 1.0;
        if (close[i] < open[i]) downside_pressure[i] += 1.0;
        if (low[i] < low[i - 1]) downside_pressure[i] += 1.0;
    }
    if (lookback > 0) {
        for (std::size_t i = lookback; i < len; ++i) {
            const double cum_up = window_sum(upside_pressure, i - lookback + 1, i);
            const double cum_down = window_sum(downside_pressure, i - lookback + 1, i);
            out[i] = cum_up - cum_down;
        }
    }
    return ema(out, 2.0, ma_lookback);
}

std::tuple<std::vector<double>, std::vector<double>, std::vector<double>> extreme_duration(
    const std::vector<double>& indicator, double upper_barrier, double lower_barrier) {
    const std::size_t len = indicator.size();
    std::vector<double> upward_extreme(len, 0.0), downward_extreme(len, 0.0), net(len, 0.0);
    for (std::size_t i = 1; i < len; ++i) {
        if (indicator[i] > upper_barrier) upward_extreme[i] = upward_extreme[i - 1] + 1.0;
        if (indicator[i] < lower_barrier) downward_extreme[i] = downward_extreme[i - 1] - 1.0;
        net[i] = upward_extreme[i] + downward_extreme[i];
    }
    // Return order as in Rust: (downward, upward, net).
    return {downward_extreme, upward_extreme, net};
}

std::vector<double> demarker(const std::vector<double>& high, const std::vector<double>& low,
                             std::size_t lookback) {
    const std::size_t len = high.size();
    std::vector<double> out(len, NAN_D);
    std::vector<double> demax(len, NAN_D), demin(len, NAN_D);
    for (std::size_t i = lookback; i < len; ++i) {
        demax[i] = high[i] > high[i - 1] ? high[i] - high[i - 1] : 0.0;
        demin[i] = low[i - 1] > low[i] ? low[i - 1] - low[i] : 0.0;
    }
    const std::vector<double> demax_ma = sma(demax, lookback);
    const std::vector<double> demin_ma = sma(demin, lookback);
    for (std::size_t i = lookback; i < len; ++i)
        out[i] = demax_ma[i] / (demax_ma[i] + demin_ma[i]);
    return out;
}

std::vector<double> disparity_index(const std::vector<double>& close, std::size_t lookback) {
    const std::size_t len = close.size();
    std::vector<double> out(len, NAN_D);
    const std::vector<double> ma = sma(close, lookback);
    for (std::size_t i = lookback; i < len; ++i)
        out[i] = (close[i] / ma[i] - 1.0) * 100.0;
    return out;
}

std::vector<double> fisher_transform(const std::vector<double>& high,
                                     const std::vector<double>& low,
                                     const std::vector<double>& close, std::size_t lookback) {
    const std::size_t len = close.size();
    std::vector<double> out(len, NAN_D);
    if (lookback > 0) {
        for (std::size_t i = lookback; i < len; ++i) {
            const double min_val = window_min(low, i - lookback + 1, i);
            const double max_val = window_max(high, i - lookback + 1, i);
            double stoch = (close[i] - min_val) / (max_val - min_val);
            stoch = 2.0 * stoch - 1.0;
            if (stoch == 1.0) stoch = 0.999;
            if (stoch == -1.0) stoch = -0.999;
            out[i] = 0.5 * std::log((1.0 + stoch) / (1.0 - stoch));
        }
    }
    return out;
}

std::vector<double> time_up(const std::vector<double>& close, std::size_t lookback) {
    const std::size_t len = close.size();
    std::vector<double> out(len, NAN_D);
    std::vector<double> up(len, 0.0), down(len, 0.0);
    // As in Rust, the run-length recurrence strides by lookback
    // (up[i - lookback]), it does not chain bar to bar.
    for (std::size_t i = lookback; i < len; ++i) {
        const double diff = close[i] - close[i - lookback];
        if (diff > 0.0) up[i] = up[i - lookback] + 1.0;
        if (diff < 0.0) down[i] = down[i - lookback] - 1.0;
        out[i] = up[i] + down[i];
    }
    return out;
}

std::vector<double> time_spent_above_below_mean(const std::vector<double>& close,
                                                std::size_t lookback) {
    const std::size_t len = close.size();
    std::vector<double> out(len, NAN_D);
    std::vector<double> up(len, 0.0), down(len, 0.0);
    const std::vector<double> ma = sma(close, lookback);
    for (std::size_t i = lookback; i < len; ++i) {
        if (close[i] > ma[i]) up[i] = up[i - 1] + 1.0;
        if (close[i] < ma[i]) down[i] = down[i - 1] - 1.0;
        out[i] = up[i] + down[i];
    }
    return out;
}

std::pair<std::vector<double>, std::vector<double>> fibonacci_timing_pattern(
    const std::vector<double>& close, double count, std::size_t step, std::size_t step_two,
    std::size_t step_three) {
    const std::size_t len = close.size();
    std::vector<double> buy(len, NAN_D), sell(len, NAN_D);
    // The Rust loops start at `step`; starting at the largest step
    // instead only changes bars where the Rust version would index
    // out of bounds (i < step_two / step_three) and panic.
    const std::size_t start = std::max({step, step_two, step_three});

    double counter = -1.0;
    for (std::size_t i = start; i < len; ++i) {
        if (close[i] < close[i - step] && close[i] < close[i - step_two] &&
            close[i] < close[i - step_three]) {
            buy[i] = counter;
            counter -= 1.0;
            if (counter == -count - 1.0) counter = 0.0;
        } else if (close[i] >= close[i - step]) {
            counter = -1.0;
            buy[i] = 0.0;
        }
    }
    counter = 1.0;
    for (std::size_t i = start; i < len; ++i) {
        if (close[i] > close[i - step] && close[i] > close[i - step_two] &&
            close[i] > close[i - step_three]) {
            sell[i] = counter;
            counter += 1.0;
            if (counter == count + 1.0) counter = 0.0;
        } else if (close[i] <= close[i - step]) {
            counter = 1.0;
            sell[i] = 0.0;
        }
    }
    return {buy, sell};
}

std::vector<double> parabolic_sar(const std::vector<double>& high,
                                  const std::vector<double>& low,
                                  const std::vector<double>& close, double af_start,
                                  double af_step, double af_max) {
    const std::size_t len = close.size();
    std::vector<double> out(len, NAN_D);
    if (len < 2) return out;

    // Seed: trend from the first two closes; EP from the first two bars;
    // the first SAR (plotted at bar 1) is bar 0's opposite extreme.
    bool up = close[1] >= close[0];
    double ep = up ? std::max(high[0], high[1]) : std::min(low[0], low[1]);
    double af = af_start;
    double sar = up ? low[0] : high[0];
    out[1] = sar;

    for (std::size_t i = 2; i < len; ++i) {
        double next = sar + af * (ep - sar);
        // Clamp: the SAR may not sit inside the current or previous
        // period's range (bars i-1 and i-2, relative to the bar the SAR
        // is being computed for).
        if (up) {
            next = std::min(next, std::min(low[i - 1], low[i - 2]));
        } else {
            next = std::max(next, std::max(high[i - 1], high[i - 2]));
        }
        // Reversal: bar i's range reaches the SAR -> switch sides. The
        // new trend's first SAR is the prior trend's EP; EP resets to
        // this bar's extreme and af to its initial value.
        if (up && low[i] < next) {
            up = false;
            out[i] = ep;
            sar = ep;
            ep = low[i];
            af = af_start;
            continue;
        }
        if (!up && high[i] > next) {
            up = true;
            out[i] = ep;
            sar = ep;
            ep = high[i];
            af = af_start;
            continue;
        }
        out[i] = next;
        sar = next;
        // New extreme point: update EP and accelerate (capped).
        if (up && high[i] > ep) {
            ep = high[i];
            af = std::min(af + af_step, af_max);
        } else if (!up && low[i] < ep) {
            ep = low[i];
            af = std::min(af + af_step, af_max);
        }
    }
    return out;
}

}  // namespace tech
