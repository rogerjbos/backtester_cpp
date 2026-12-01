// ============================================================================
//  strategies/sample.cpp — shared indicator helpers.
//  (Counterpart of the Rust src/signals/sample.rs.) Line-for-line ports;
//  see sample.h for the conventions and the sma() warmup quirk.
// ============================================================================

#include "sample.h"

#include <cmath>

#include "backtester.h"  // NAN_D

std::vector<double> sma(const std::vector<double>& s, std::size_t lookback) {
    const std::size_t len = s.size();
    std::vector<double> out(len, NAN_D);
    if (lookback == 0) return out;  // Rust would average an empty slice and panic
    // First valid value at index lookback - 1 (the first full window).
    // The Rust loop starts at i = lookback and never emits that window —
    // an off-by-one, corrected here (Roger opted for correctness over
    // exact comparability, 2026-11-15).
    for (std::size_t i = lookback - 1; i < len; ++i) {
        double sum = 0.0;
        for (std::size_t k = i - lookback + 1; k <= i; ++k) sum += s[k];
        out[i] = sum / static_cast<double>(lookback);
    }
    return out;
}

// Index just past the last NaN of the SMA seed — where smoothing starts.
// (The Rust code recomputes this with a scan in both ema and smoothed_ma.)
static std::size_t seed_end(const std::vector<double>& out) {
    std::size_t lb = 0;
    for (std::size_t i = 0; i < out.size(); ++i)
        if (std::isnan(out[i])) lb = i + 1;
    return lb;
}

std::vector<double> ema(const std::vector<double>& s, double alpha, std::size_t lookback) {
    const std::size_t len = s.size();
    const double a = alpha / static_cast<double>(lookback + 1);
    const double beta = 1.0 - a;
    std::vector<double> out = sma(s, lookback);
    const std::size_t lb = seed_end(out);
    if (lb + 1 < len) {
        out[lb + 1] = s[lb + 1] * a + out[lb] * beta;
        for (std::size_t i = lb + 2; i < len; ++i) out[i] = s[i] * a + out[i - 1] * beta;
    }
    return out;
}

std::vector<double> smoothed_ma(const std::vector<double>& s, double alpha,
                                std::size_t lookback) {
    const std::size_t len = s.size();
    const double a = alpha / static_cast<double>(lookback + 1);
    const double beta = 1.0 - a;
    std::vector<double> out = sma(s, lookback);
    const std::size_t lb = seed_end(out);
    for (std::size_t i = lb + 1; i < len; ++i) out[i] = s[i] * a + out[i - 1] * beta;
    return out;
}

std::vector<double> rsi(const std::vector<double>& close, std::size_t lookback) {
    const std::size_t len = close.size();
    std::vector<double> diff(len, NAN_D), pos(len, 0.0), neg(len, 0.0), out(len, 0.0);
    for (std::size_t i = 1; i < len; ++i) diff[i] = close[i] - close[i - 1];
    for (std::size_t i = 1; i < len; ++i) {
        if (diff[i] > 0.0) pos[i] = diff[i];
        else if (diff[i] < 0.0) neg[i] = std::fabs(diff[i]);
    }
    const std::vector<double> pos_smoothed = smoothed_ma(pos, 2.0, lookback);
    const std::vector<double> neg_smoothed = smoothed_ma(neg, 2.0, lookback);
    for (std::size_t i = 1; i < len; ++i)
        out[i] = 100.0 - (100.0 / (1.0 + pos_smoothed[i] / neg_smoothed[i]));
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
    return {diff, ema(diff, 2.0, signal_ema)};
}
