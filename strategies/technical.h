// ============================================================================
//  strategies/technical.h — the technical-indicator helper library.
//  (Counterpart of the Rust src/signals/technical.rs.)
//
//  These are the foundational helpers many strategies build on. They live
//  in namespace `tech` because technical.rs carries its OWN versions of
//  sma / ema / smoothed_ma / rsi / macd, and they differ from the sample.rs
//  versions in sample.h — most importantly, technical::smoothed_ma uses an
//  internal lookback of 2*lookback - 1 with hard-coded seed indices, where
//  sample::smoothed_ma scans for the seed. Strategies that draw on
//  technical.rs in Rust should use these.
//
//  Conventions, as in the Rust versions:
//   - Series are plain vectors; NaN marks "not yet computable".
//   - Window statistics follow polars: nulls (NaN here) are skipped, and
//     a window with no valid bar at all yields NaN.
//   - volatility() is the rolling POPULATION standard deviation
//     (the Rust code calls polars .std(0), i.e. ddof = 0).
//
//  Corrections vs the Rust source (Roger: correctness over exact
//  comparability, 2026-11-15):
//   - sma() and volatility() emit their first value at index lookback - 1
//     (the first full window). The Rust loops start at lookback and never
//     emit that window — the same off-by-one already corrected in
//     sample::sma. Window VALUES are unchanged; ema() finds its seed by
//     scanning for the last NaN, so it adapts automatically.
//   - volatility_adjusted_moving_average(): the Rust "first value" line
//     out[1] is dead — the smoothing loop restarts at i = 1 and overwrites
//     it from out[0] = 0.0, anchoring the whole series at 0 until the long
//     lookback ends. Here the loop starts at i = 2, so the seed line is
//     live and the series anchors at the first price instead.
// ============================================================================
#pragma once

#include <cstddef>
#include <tuple>
#include <utility>
#include <vector>

namespace tech {

// Simple moving average; NaN before index `lookback - 1`.
std::vector<double> sma(const std::vector<double>& s, std::size_t lookback);

// Daily percentage returns; NaN at index 0 and wherever either close
// is missing or the previous close is not positive.
std::vector<double> pct_returns(const std::vector<double>& close);

// Rolling SAMPLE standard deviation (n - 1 denominator — pandas'
// rolling().std(), which the Python model uses) of the `window`
// returns ending at each bar. NaN until a full window of valid
// returns exists, and NaN wherever the window contains a NaN: the
// same warm-up behaviour as the Python rolling windows.
std::vector<double> rolling_std(const std::vector<double>& r, 
                     std::size_t window);

// Median of the valid values in v[lo, hi] (inclusive), or NaN when
// fewer than min_count valid values are present.
double window_median(const std::vector<double>& v, std::size_t lo,
                     std::size_t hi, std::size_t min_count,
                     std::vector<double>& scratch);


// Exponential moving average, seeded with the SMA. The effective
// smoothing factor is alpha / (lookback + 1).
std::vector<double> ema(const std::vector<double>& s, double alpha, std::size_t lookback);

// Smoothed MA: like ema, but the internal lookback is 2*lookback - 1 and
// the seed indices are hard-coded from it (see technical.cpp).
std::vector<double> smoothed_ma(const std::vector<double>& s, double alpha,
                                std::size_t lookback);

// Rolling population standard deviation over the trailing window.
std::vector<double> volatility(const std::vector<double>& s, std::size_t lookback);

// Volatility-adjusted MA: an EMA whose alpha is 0.2 * (short-window vol /
// long-window vol), 0 before the long lookback. Returns all-zeroes when
// the series is too short, as in the Rust version.
std::vector<double> volatility_adjusted_moving_average(
    const std::vector<double>& s, std::size_t lookback_volatility_short,
    std::size_t lookback_volatility_long);

// MACD: (macd line, signal line). The macd line is 0 before `long_ema`.
std::pair<std::vector<double>, std::vector<double>> macd(const std::vector<double>& s,
                                                         std::size_t long_ema,
                                                         std::size_t short_ema,
                                                         std::size_t signal_ema);

// Average true range, smoothed with smoothed_ma. NOTE: as written in the
// Rust source, the true range uses the CURRENT bar's close (so the max is
// usually just high - low); atr_ema below uses the previous close.
std::vector<double> atr(const std::vector<double>& close, const std::vector<double>& high,
                        const std::vector<double>& low, std::size_t lookback);

// ATR with the textbook previous-close true range, smoothed with ema
// over an internal lookback of 2*lookback - 1.
std::vector<double> atr_ema(const std::vector<double>& close, const std::vector<double>& high,
                            const std::vector<double>& low, std::size_t lookback);

// Relative Strength Index (0-100), built on smoothed_ma with alpha = 2.
// out[0] is 0, as in the Rust version.
std::vector<double> rsi(const std::vector<double>& close, std::size_t lookback);

// Stochastic oscillator: (raw %K * 100, stoch, signal). Which of the last
// two are filled depends on the slowing / smoothing flags, as in Rust.
std::tuple<std::vector<double>, std::vector<double>, std::vector<double>>
stochastic_oscillator(const std::vector<double>& close, const std::vector<double>& high,
                      const std::vector<double>& low, std::size_t lookback, bool slowing,
                      bool smoothing, std::size_t slowing_period,
                      std::size_t smoothing_period);

// Bollinger bands: (upper, lower) = SMA +/- sd * volatility.
std::pair<std::vector<double>, std::vector<double>> bollinger_bands(
    const std::vector<double>& close, std::size_t lookback, double standard_deviation);

// Augmented Bollinger bands: (upper, lower) from the EMAs and
// volatilities of high and low separately.
std::pair<std::vector<double>, std::vector<double>> augmented_bollinger_bands(
    const std::vector<double>& high, const std::vector<double>& low, std::size_t lookback,
    double standard_deviation);

// K volatility band: (upper, lower, middle) around the window's
// high/low midpoint, offset by multiplier * volatility.
std::tuple<std::vector<double>, std::vector<double>, std::vector<double>>
k_volatility_band(const std::vector<double>& close, const std::vector<double>& high,
                  const std::vector<double>& low, std::size_t lookback, double multiplier);

// RSI of the RSI/ATR ratio (infinities in the ratio become 0 first).
std::vector<double> rsi_atr(const std::vector<double>& close, const std::vector<double>& high,
                            const std::vector<double>& low, std::size_t lookback_rsi,
                            std::size_t lookback_atr, std::size_t lookback_rsi_atr);

// Trend intensity: percentage of the trailing window's bars whose
// close-minus-SMA difference is positive.
std::vector<double> trend_intensity_indicator(const std::vector<double>& close,
                                              std::size_t lookback);

// Aroon: (up, down). The window ends at bar i - 1, as in the Rust source.
std::pair<std::vector<double>, std::vector<double>> aroon(const std::vector<double>& close,
                                                          const std::vector<double>& high,
                                                          const std::vector<double>& low,
                                                          std::size_t lookback);

// ADX: (di_plus, di_minus, adx, smoothed_adx). NOTE: the Rust source's
// ATR workaround divides by a constant 1.0, so the DIs are NOT actually
// ATR-normalized; ported as written (see technical.cpp).
std::tuple<std::vector<double>, std::vector<double>, std::vector<double>,
           std::vector<double>>
adx(const std::vector<double>& close, const std::vector<double>& high,
    const std::vector<double>& low, std::size_t lookback);

// Awesome oscillator: SMA(short) - SMA(long) of the high/low midpoint.
std::vector<double> awesome_oscillator(const std::vector<double>& high,
                                       const std::vector<double>& low,
                                       std::size_t lookback_long, std::size_t lookback_short);

// Donchian channel: (low, high, median) over the window ending at
// bar i - 1, as in the Rust source.
std::tuple<std::vector<double>, std::vector<double>, std::vector<double>> donchian(
    const std::vector<double>& high, const std::vector<double>& low, std::size_t lookback);

// Keltner channel: (upper, lower) = EMA +/- atr_ema * multiplier.
std::pair<std::vector<double>, std::vector<double>> keltner_channel(
    const std::vector<double>& close, const std::vector<double>& high,
    const std::vector<double>& low, std::size_t ma_lookback, std::size_t atr_lookback,
    std::size_t multiplier);

// Squeeze flags: 0.001 where the Bollinger bands sit inside the Keltner
// channel, else 0. (The Rust version also computes a momentum delta and
// discards it; only the flags are returned there too.)
std::vector<double> squeeze(const std::vector<double>& close, const std::vector<double>& high,
                            const std::vector<double>& low, std::size_t boll_lookback,
                            double boll_vol, std::size_t kelt_lookback,
                            std::size_t multiplier);

// Supertrend, built on atr_ema.
std::vector<double> supertrend(const std::vector<double>& close, const std::vector<double>& high,
                               const std::vector<double>& low, std::size_t lookback,
                               double multiplier);

// Parabolic SAR (Wilder). NOT from technical.rs — there is no PSAR in
// the Rust code; this follows the construction on Wikipedia
// ("Parabolic SAR"): SAR advances by af * (EP - SAR), af starts at
// af_start, grows by af_step on each new extreme point, capped at
// af_max; the SAR is clamped to the nearer bound of the two prior bars'
// ranges, and a bar whose range reaches the SAR flips the trend, with
// the new trend's first SAR set to the prior trend's EP. out[i] is the
// SAR plotted at bar i (computed from data through bar i - 1); out[0]
// is NaN. The initial trend is seeded from the first two closes.
std::vector<double> parabolic_sar(const std::vector<double>& high,
                                  const std::vector<double>& low,
                                  const std::vector<double>& close, double af_start,
                                  double af_step, double af_max);

// Vertical horizontal indicator: window range / summed absolute changes.
std::vector<double> vertical_horizontal_indicator(const std::vector<double>& close,
                                                  std::size_t lookback);

// Ichimoku: (kijun, tenkan, senkou_span_a, senkou_span_b). The spans are
// stored displaced forward by senkou_span_projection, as in the Rust
// version, so index i holds the value plotted at bar i.
std::tuple<std::vector<double>, std::vector<double>, std::vector<double>,
           std::vector<double>>
ichimoku(const std::vector<double>& close, const std::vector<double>& high,
         const std::vector<double>& low, std::size_t kijun_lookback,
         std::size_t tenkan_lookback, std::size_t chikou_lookback,
         std::size_t senkou_span_projection, std::size_t senkou_span_b_lookback);

// Countdown indicator: EMA of the windowed up/down pressure difference.
std::vector<double> countdown_indicator(const std::vector<double>& open,
                                        const std::vector<double>& high,
                                        const std::vector<double>& low,
                                        const std::vector<double>& close, std::size_t lookback,
                                        std::size_t ma_lookback);

// Extreme duration: (downward, upward, net) run-lengths of the indicator
// beyond the barriers. Note the return order — downward first.
std::tuple<std::vector<double>, std::vector<double>, std::vector<double>> extreme_duration(
    const std::vector<double>& indicator, double upper_barrier, double lower_barrier);

// DeMarker indicator.
std::vector<double> demarker(const std::vector<double>& high, const std::vector<double>& low,
                             std::size_t lookback);

// Disparity index: (close / SMA - 1) * 100.
std::vector<double> disparity_index(const std::vector<double>& close, std::size_t lookback);

// Fisher transform of the close's position in its trailing range.
std::vector<double> fisher_transform(const std::vector<double>& high,
                                     const std::vector<double>& low,
                                     const std::vector<double>& close, std::size_t lookback);

// Time's up: stride-`lookback` run-length of the lookback-period change.
std::vector<double> time_up(const std::vector<double>& close, std::size_t lookback);

// Signed run-length of consecutive closes above / below their SMA.
std::vector<double> time_spent_above_below_mean(const std::vector<double>& close,
                                                std::size_t lookback);

// Fibonacci timing pattern: (buy, sell) counter series.
std::pair<std::vector<double>, std::vector<double>> fibonacci_timing_pattern(
    const std::vector<double>& close, double count, std::size_t step, std::size_t step_two,
    std::size_t step_three);

}  // namespace tech
