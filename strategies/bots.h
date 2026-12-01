// ============================================================================
//  strategies/bots.h — bot strategies.
//  (Counterpart of the Rust src/signals/bots.rs.)
// ============================================================================
#pragma once

#include "backtester.h"

// TD Waldo 5, continuation form: close flat vs the previous close
// (relative move < tol) after a rise = buy, after a fall = sell.
// param > 0 overrides the tolerance (default 0.0005 = 5 bps).
BuySell pattern_td_waldo_5(const Frame& df, double param);

// --- The rest of bots.rs, ported 2026-11-16. These use the
// technical.rs helpers (namespace tech), as in the Rust file. Several
// Rust bugs were fixed in the port — the stochastic barrier scale, and
// dead bearish branches in pattern_engulfing, pattern_marubozu and
// pattern_three_methods; see bots.cpp. pattern_td_waldo_2_outside and
// pattern_td_waldo_5_rev are in bots.rs but are not registered in
// strategy_config.rs; both were ported and registered anyway —
// waldo_2_outside then moved to proprietary.cpp on 2026-11-16 (it was
// verdict-good in both the LC and SC runs), waldo_5_rev remains below. ---
BuySell contrarian_aug_bbands(const Frame& df, double param);
BuySell contrarian_bbands(const Frame& df, double param);
BuySell contrarian_dual_bbands(const Frame& df, double param);
BuySell contrarian_countdown_duration(const Frame& df, double param);
BuySell contrarian_countdown_extremes(const Frame& df, double param);
BuySell k_extreme_duration(const Frame& df, double param);
BuySell contrarian_demarker_extremes(const Frame& df, double param);
BuySell contrarian_disparity_extremes(const Frame& df, double param);
BuySell contrarian_fisher_duration(const Frame& df, double param);
BuySell contrarian_fisher_extremes(const Frame& df, double param);
BuySell contrarian_real_range_extremes(const Frame& df, double param);
BuySell contrarian_rsi_divergences(const Frame& df, double param);
BuySell contrarian_rsi_duration(const Frame& df, double param);
BuySell contrarian_rsi_extremes(const Frame& df, double param);
BuySell contrarian_stochastic_divergences(const Frame& df, double param);
BuySell contrarian_stochastic_duration(const Frame& df, double param);
BuySell contrarian_stochastic_extremes(const Frame& df, double param);
BuySell contrarian_time_up_extremes(const Frame& df, double param);
BuySell contrarian_tsabm(const Frame& df, double param);
BuySell pattern_differentials(const Frame& df, double param);
BuySell pattern_engulfing(const Frame& df, double param);
BuySell pattern_fibonacci_timing(const Frame& df, double param);
BuySell pattern_hammer(const Frame& df, double param);
BuySell pattern_marubozu(const Frame& df, double param);
BuySell pattern_piercing(const Frame& df, double param);
BuySell pattern_td_camouflage(const Frame& df, double param);
BuySell pattern_td_clopwin(const Frame& df, double param);
BuySell pattern_td_trap(const Frame& df, double param);
// TD Waldo 5, reversal form (the shared helper's other reading).
BuySell pattern_td_waldo_5_rev(const Frame& df, double param);
BuySell pattern_td_waldo_6(const Frame& df, double param);
BuySell pattern_td_waldo_8(const Frame& df, double param);
BuySell pattern_three_methods(const Frame& df, double param);

BuySell pattern_td_waldo_2(const Frame& df, double param);
BuySell pattern_three_line_strike(const Frame& df, double param);
