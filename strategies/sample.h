// ============================================================================
//  strategies/sample.h — shared indicator helpers.
//  (Counterpart of the Rust src/signals/sample.rs, where sma / ema /
//  smoothed_ma / rsi / macd live for all the signal modules to share.)
//
//  All helpers take and return plain value vectors, NaN marking "not yet
//  computable" — the same convention as the Rust versions. One correction
//  vs the Rust sma(): the first valid value is at index lookback - 1
//  (the first full window); the Rust loop starts at i = lookback and
//  never emits that window. ema / smoothed_ma seed from the SMA and
//  start smoothing at the index after the last NaN of the seed, so they
//  pick the correction up automatically.
// ============================================================================
#pragma once

#include <cstddef>
#include <utility>
#include <vector>

// Simple moving average; NaN before index `lookback - 1`.
std::vector<double> sma(const std::vector<double>& s, std::size_t lookback);

// Exponential moving average, seeded with the SMA. The effective
// smoothing factor is alpha / (lookback + 1); callers pass alpha = 2,
// giving the usual 2 / (lookback + 1).
std::vector<double> ema(const std::vector<double>& s, double alpha, std::size_t lookback);

// The smoothed MA used inside RSI: same seeding as ema, smoothing
// applied from the first index after the seed.
std::vector<double> smoothed_ma(const std::vector<double>& s, double alpha,
                                std::size_t lookback);

// Relative Strength Index (0-100), built on smoothed_ma with alpha = 2.
// out[0] is 0, as in the Rust version.
std::vector<double> rsi(const std::vector<double>& close, std::size_t lookback);

// MACD: (macd line, signal line). The macd line is 0 before index
// `long_ema`, as in the Rust version.
std::pair<std::vector<double>, std::vector<double>> macd(const std::vector<double>& s,
                                                         std::size_t long_ema,
                                                         std::size_t short_ema,
                                                         std::size_t signal_ema);
