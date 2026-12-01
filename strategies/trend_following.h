// ============================================================================
//  strategies/trend_following.h — trend-following strategies.
//  (Counterpart of the Rust src/signals/trend_following.rs.)
// ============================================================================
#pragma once

#include "backtester.h"

// 200-day SMA + market structure. See trend_following.cpp for the notes.
BuySell sma200_structure(const Frame& df, double param);

// --- The rest of trend_following.rs, ported 2026-11-16. All use the
// technical.rs helpers (namespace tech), as in the Rust file. Three
// Rust bugs were fixed in the port, at elder_impulse_2,
// donchian_indicator and tf6_supertrend_flip — those three strategies
// moved to proprietary.cpp on 2026-11-16 (the "good" verdict set), and
// their notes moved with them.
// Note: the two Donchian implementations were renamed on 2026-11-16 so
// each name matches its behaviour — in the Rust, donchian_indicator is
// the mean-reversion version and donchian_indicator_inverse the
// breakout; here it is the other way round. donchian_indicator (the
// breakout) is in proprietary.cpp; the inverse remains below.

BuySell fibonacci_range(const Frame& df, double param);
BuySell heikin_ashi(const Frame& df, double param);
BuySell inside_candle(const Frame& df, double param);
BuySell aroon_oscillator(const Frame& df, double param);
BuySell adx_indicator(const Frame& df, double param);
// Registered as "awesome" in strategy_config.rs.
BuySell awesome_indicator(const Frame& df, double param);
BuySell donchian_indicator_inverse(const Frame& df, double param);
BuySell macd_change(const Frame& df, double param);
BuySell squeeze_momentum(const Frame& df, double param);
BuySell vertical_horizontal_cross(const Frame& df, double param);
BuySell trend_intensity_ind(const Frame& df, double param);
BuySell tf1_ma(const Frame& df, double param);
BuySell tf2_ma(const Frame& df, double param);
// param is the oversold level: buy when RSI(20) < param, sell when
// RSI(20) > 100 - param. Registered as rsi_level_15 .. rsi_level_35.
BuySell rsi_level(const Frame& df, double param);
BuySell tf3_rsi_ma(const Frame& df, double param);
BuySell tf4_macd(const Frame& df, double param);
BuySell tf5_ma_slope(const Frame& df, double param);
BuySell tf9_tii(const Frame& df, double param);
BuySell tf10_ma(const Frame& df, double param);
BuySell tf11_rsi_neutrality(const Frame& df, double param);
BuySell tf14_catapult(const Frame& df, double param);
