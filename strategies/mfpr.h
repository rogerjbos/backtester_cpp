// ============================================================================
//  strategies/mfpr.h — MFPR (candlestick pattern) strategies.
//  (Counterpart of the Rust src/signals/mfpr.rs.)
//
//  Fully ported 2026-11-16 (the first eight on 2026-11-15, the rest
//  the next day). Two Rust bugs were fixed in the second batch — the
//  dead bearish branch in tower and the wrong signal guard in
//  candlestick_double_trouble; two more suspect spots (inside_up_down,
//  quintuplets) are ported as written and flagged in mfpr.cpp. Note:
//  strategy_config.rs also registers an mfpr::spinning_top that is not
//  in the mfpr.rs source Roger pasted (only spinning_top_orig and its
//  commented-out variants are), so it is not ported.
// ============================================================================
#pragma once

#include "backtester.h"

// Price-scale thresholds from mfpr.rs: get_body / get_wick map a price
// level to the absolute body / wick size that counts as significant at
// that level. The strategies compute them ONCE per frame from close[1],
// exactly as in the Rust code, so they are per-ticker constants, not
// per-bar values.
double get_body(double c);
double get_wick(double c);

BuySell contrarian_doji_rsi(const Frame& df, double param);
BuySell trend_fol_marubozu_k_vol_bands(const Frame& df, double param);

// --- The rest of mfpr.rs, ported 2026-11-16. ---
BuySell hikkake(const Frame& df, double param);
BuySell tasuki(const Frame& df, double param);
BuySell three_candles(const Frame& df, double param);
BuySell three_methods(const Frame& df, double param);
BuySell bottle(const Frame& df, double param);
// Registered as "double_trouble"; the Rust double_trouble(df, lookback)
// helper with lookback 1.
BuySell double_trouble_1(const Frame& df, double param);
BuySell quintuplets_0005(const Frame& df, double param);
BuySell quintuplets_2(const Frame& df, double param);
BuySell quintuplets_10(const Frame& df, double param);
BuySell quintuplets_50(const Frame& df, double param);
BuySell slingshot(const Frame& df, double param);
BuySell abandoned_baby(const Frame& df, double param);
BuySell harami_flexible(const Frame& df, double param);
BuySell harami_strict(const Frame& df, double param);
BuySell inside_up_down(const Frame& df, double param);
BuySell on_neck(const Frame& df, double param);
BuySell spinning_top_orig(const Frame& df, double param);
BuySell stick_sandwich(const Frame& df, double param);
BuySell tower(const Frame& df, double param);
BuySell blockade(const Frame& df, double param);
BuySell doppleganger(const Frame& df, double param);
BuySell euphoria(const Frame& df, double param);
BuySell shrinking(const Frame& df, double param);
BuySell heikin_ashi_double_trouble(const Frame& df, double param);
BuySell heikin_ashi_euphoria(const Frame& df, double param);
BuySell heikin_ashi_tasuki(const Frame& df, double param);
// param is the ATR multiplier (registered at 2.0).
BuySell candlestick_double_trouble(const Frame& df, double param);
BuySell candlestick_tasuki(const Frame& df, double param);
// Registered as "trend_fol_3candle_ma" in all_strategies (and under
// its full name in another list).
BuySell trend_following_3candle_ma(const Frame& df, double param);
BuySell trend_fol_bottle_stoch(const Frame& df, double param);
BuySell trend_fol_2trouble_rsi(const Frame& df, double param);
BuySell trend_fol_h_trend_intensity(const Frame& df, double param);
BuySell contrarian_barrier_rsi_atr(const Frame& df, double param);
BuySell contrarian_engulfing_bbands(const Frame& df, double param);
BuySell contrarian_euphoria_k_env(const Frame& df, double param);
BuySell contrarian_piercing_stoch(const Frame& df, double param);

BuySell hammer(const Frame& df, double param);
BuySell h(const Frame& df, double param);
