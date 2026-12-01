// ============================================================================
//  strategies/registry.cpp — the STRATEGIES registry.
//  (Counterpart of the Rust strategy_config.rs.)
// ============================================================================

#include "registry.h"

#include "bots.h"
#include "combinations.h"
#include "demark.h"
#include "mfpr.h"
#include "other.h"
#include "proprietary.h"
#include "private.h"
#include "technical.h"
#include "trend_following.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

// One line per strategy: {name, function, default param} — plus a
// fourth field, true, on the production set (the verdict-good entries
// implemented in proprietary.cpp; 41 names today). Keep the flag in
// step when a strategy moves into or out of proprietary.cpp:
//   grep -c ', true}' strategies/registry.cpp   must equal the number
//   of registered proprietary names.
const std::vector<Strategy> STRATEGIES = {
    // private strategies (testing-only experiments)
    {"vol_adj_momentum", &vol_adj_momentum, 0.5},
    {"vol_adj_momentum_b025", &vol_adj_momentum, 0.25},
    {"vol_adj_momentum_b100", &vol_adj_momentum, 1.0},
    {"vol_adj_momentum_l63", &vol_adj_momentum_lb, 63},
    {"vol_adj_momentum_l252", &vol_adj_momentum_lb, 252},
    {"vol_adj_momentum_h", &vol_adj_momentum_h, 0.5},
    {"vol_adj_momentum_h_b025", &vol_adj_momentum_h, 0.25},
    {"vol_adj_momentum_h_b100", &vol_adj_momentum_h, 1.0},
    {"vol_adj_momentum_h_l63", &vol_adj_momentum_lb_h, 63},
    {"vol_adj_momentum_h_l252", &vol_adj_momentum_lb_h, 252},
    {"volatility_boundary", &volatility_boundary, 1.25},
    {"volatility_boundary_b100", &volatility_boundary, 1.0},
    {"volatility_boundary_b150", &volatility_boundary, 1.5},
    {"volatility_boundary_b200", &volatility_boundary, 2.0},
    {"volatility_boundary_w125", &volatility_boundary_w, 125},
    {"volatility_boundary_125_150", &volatility_boundary_125_150, 0.0},
    // end private
    {"sma200_structure", &sma200_structure, 200.0},
    {"rsi_close_200", &sma_close, 200.0, true},
    {"tf12_vama", &tf12_vama, 0.0, true},
    {"ichimoku_cloud", &ichimoku_cloud, 0.0, true},
    {"tf7_ma", &tf7_ma, 0.0, true},
    {"tf7_psar_ma", &tf7_psar_ma, 0.0, true},
    {"rsi_close_50", &sma_close, 50.0, true},
    {"rsi_close_100", &sma_close, 100.0, true},
    {"contrarian_rsi_cross", &contrarian_rsi_cross, 0.0, true},
    {"contrarian_stochastic_cross", &contrarian_stochastic_cross, 0.0, true},
    {"pattern_td_waldo_5", &pattern_td_waldo_5, 0.0},
    {"key_reversal", &key_reversal, 0.0, true},
    {"contrarian_aug_bbands", &contrarian_aug_bbands, 0.0},
    {"contrarian_bbands", &contrarian_bbands, 0.0},
    {"contrarian_dual_bbands", &contrarian_dual_bbands, 0.0},
    {"contrarian_countdown_cross", &contrarian_countdown_cross, 0.0, true},
    {"contrarian_countdown_duration", &contrarian_countdown_duration, 0.0},
    {"contrarian_countdown_extremes", &contrarian_countdown_extremes, 0.0},
    {"k_extreme_duration", &k_extreme_duration, 0.0},
    {"contrarian_demarker_cross", &contrarian_demarker_cross, 0.0, true},
    {"contrarian_demarker_extremes", &contrarian_demarker_extremes, 0.0},
    {"contrarian_disparity_extremes", &contrarian_disparity_extremes, 0.0},
    {"contrarian_fisher_duration", &contrarian_fisher_duration, 0.0},
    {"contrarian_fisher_extremes", &contrarian_fisher_extremes, 0.0},
    {"contrarian_real_range_extremes", &contrarian_real_range_extremes, 0.0},
    {"contrarian_rsi_divergences", &contrarian_rsi_divergences, 0.0},
    {"contrarian_rsi_duration", &contrarian_rsi_duration, 0.0},
    {"contrarian_rsi_extremes", &contrarian_rsi_extremes, 0.0},
    {"contrarian_stochastic_divergences", &contrarian_stochastic_divergences, 0.0},
    {"contrarian_stochastic_duration", &contrarian_stochastic_duration, 0.0},
    {"contrarian_stochastic_extremes", &contrarian_stochastic_extremes, 0.0},
    {"contrarian_time_up_extremes", &contrarian_time_up_extremes, 0.0},
    {"contrarian_tsabm", &contrarian_tsabm, 0.0},
    {"pattern_differentials", &pattern_differentials, 0.0},
    {"pattern_engulfing", &pattern_engulfing, 0.0},
    {"pattern_fibonacci_timing", &pattern_fibonacci_timing, 0.0},
    {"pattern_hammer", &pattern_hammer, 0.0},
    {"pattern_marubozu", &pattern_marubozu, 0.0},
    {"pattern_piercing", &pattern_piercing, 0.0},
    {"pattern_td_camouflage", &pattern_td_camouflage, 0.0},
    {"pattern_td_clop", &pattern_td_clop, 0.0, true},
    {"pattern_td_clopwin", &pattern_td_clopwin, 0.0},
    {"pattern_td_open", &pattern_td_open, 0.0, true},
    {"pattern_td_trap", &pattern_td_trap, 0.0},
    {"pattern_td_waldo_2", &pattern_td_waldo_2, 0.0},
    {"pattern_td_waldo_2_outside", &pattern_td_waldo_2_outside, 0.0, true},
    {"pattern_td_waldo_5_rev", &pattern_td_waldo_5_rev, 0.0},
    {"pattern_td_waldo_6", &pattern_td_waldo_6, 0.0},
    {"pattern_td_waldo_8", &pattern_td_waldo_8, 0.0},
    {"pattern_three_line_strike", &pattern_three_line_strike, 0.0},
    {"pattern_three_methods", &pattern_three_methods, 0.0},
    {"barrier", &barrier, 0.0, true},
    {"barrier_1pct", &barrier, 0.01, true},
    {"barrier_2pct", &barrier, 0.02, true},
    {"tweezers", &tweezers, 0.0, true},
    {"mirror", &mirror, 0.0, true},
    {"mirror_1pct", &mirror, 0.01, true},
    {"mirror_2pct", &mirror, 0.02, true},
    {"marubozu", &marubozu, 0.0, true},
    {"contrarian_doji_rsi", &contrarian_doji_rsi, 0.0},
    {"trend_fol_marubozu_k_vol_bands", &trend_fol_marubozu_k_vol_bands, 0.0},
    {"star", &star, 0.0, true},
    {"hammer", &hammer, 0.0},
    // The rest of trend_following.rs, ported 2026-11-16 (params as in
    // strategy_config.rs; awesome_indicator is registered as "awesome"
    // there, and rsi_level comes from its parameterized list).
    {"fibonacci_range", &fibonacci_range, 0.0},
    {"elder_impulse_1", &elder_impulse_1, 0.0, true},
    {"elder_impulse_2", &elder_impulse_2, 0.0, true},
    {"elder_impulse_3", &elder_impulse_3, 0.0, true},
    {"gri_index", &gri_index, 0.0, true},
    {"slope_indicator", &slope_indicator, 0.0, true},
    {"heikin_ashi", &heikin_ashi, 0.0},
    {"inside_candle", &inside_candle, 0.0},
    {"aroon_oscillator", &aroon_oscillator, 0.0},
    {"adx_indicator", &adx_indicator, 0.0},
    {"awesome", &awesome_indicator, 0.0},
    {"donchian_indicator", &donchian_indicator, 0.0, true},
    {"donchian_indicator_inverse", &donchian_indicator_inverse, 0.0},
    {"macd_change", &macd_change, 0.0},
    {"squeeze_momentum", &squeeze_momentum, 0.0},
    {"supertrend_indicator", &supertrend_indicator, 0.0, true},
    {"vertical_horizontal_cross", &vertical_horizontal_cross, 0.0},
    {"trend_intensity_ind", &trend_intensity_ind, 0.0},
    {"tf1_ma", &tf1_ma, 0.0},
    {"tf2_ma", &tf2_ma, 0.0},
    {"rsi_level_15", &rsi_level, 15.0},
    {"rsi_level_20", &rsi_level, 20.0},
    {"rsi_level_25", &rsi_level, 25.0},
    {"rsi_level_30", &rsi_level, 30.0},
    {"rsi_level_35", &rsi_level, 35.0},
    {"tf3_rsi_ma", &tf3_rsi_ma, 0.0},
    {"tf4_macd", &tf4_macd, 0.0},
    {"tf5_ma_slope", &tf5_ma_slope, 0.0},
    {"tf6_supertrend_flip", &tf6_supertrend_flip, 0.0, true},
    {"tf9_tii", &tf9_tii, 0.0},
    {"tf10_ma", &tf10_ma, 0.0},
    {"tf11_rsi_neutrality", &tf11_rsi_neutrality, 0.0},
    {"tf13_rsi_supertrend", &tf13_rsi_supertrend, 0.0, true},
    {"tf14_catapult", &tf14_catapult, 0.0},
    // The rest of mfpr.rs, ported 2026-11-16 (params as in
    // strategy_config.rs; candlestick_double_trouble's param is its
    // ATR multiplier, registered at 2.0).
    {"hikkake", &hikkake, 0.0},
    {"tasuki", &tasuki, 0.0},
    {"three_candles", &three_candles, 0.0},
    {"three_methods", &three_methods, 0.0},
    {"bottle", &bottle, 0.0},
    {"double_trouble", &double_trouble_1, 0.0},
    {"h", &h, 0.0},
    {"quintuplets_0005", &quintuplets_0005, 0.0},
    {"quintuplets_2", &quintuplets_2, 0.0},
    {"quintuplets_10", &quintuplets_10, 0.0},
    {"quintuplets_50", &quintuplets_50, 0.0},
    {"slingshot", &slingshot, 0.0},
    {"abandoned_baby", &abandoned_baby, 0.0},
    {"doji", &doji, 0.0, true},
    {"engulfing", &engulfing, 0.0, true},
    {"harami_flexible", &harami_flexible, 0.0},
    {"harami_strict", &harami_strict, 0.0},
    {"inside_up_down", &inside_up_down, 0.0},
    {"on_neck", &on_neck, 0.0},
    {"piercing", &piercing, 0.0, true},
    {"spinning_top_orig", &spinning_top_orig, 0.0},
    {"stick_sandwich", &stick_sandwich, 0.0},
    {"tower", &tower, 0.0},
    {"blockade", &blockade, 0.0},
    {"doppleganger", &doppleganger, 0.0},
    {"euphoria", &euphoria, 0.0},
    {"shrinking", &shrinking, 0.0},
    {"heikin_ashi_doji", &heikin_ashi_doji, 0.0, true},
    {"heikin_ashi_double_trouble", &heikin_ashi_double_trouble, 0.0},
    {"heikin_ashi_euphoria", &heikin_ashi_euphoria, 0.0},
    {"heikin_ashi_tasuki", &heikin_ashi_tasuki, 0.0},
    {"candlestick_doji", &candlestick_doji, 0.0, true},
    {"candlestick_double_trouble", &candlestick_double_trouble, 2.0},
    {"candlestick_tasuki", &candlestick_tasuki, 0.0},
    {"trend_fol_3candle_ma", &trend_following_3candle_ma, 0.0},
    {"trend_fol_bottle_stoch", &trend_fol_bottle_stoch, 0.0},
    {"trend_fol_2trouble_rsi", &trend_fol_2trouble_rsi, 0.0},
    {"trend_fol_h_trend_intensity", &trend_fol_h_trend_intensity, 0.0},
    {"contrarian_barrier_rsi_atr", &contrarian_barrier_rsi_atr, 0.0},
    {"contrarian_engulfing_bbands", &contrarian_engulfing_bbands, 0.0},
    {"contrarian_euphoria_k_env", &contrarian_euphoria_k_env, 0.0},
    {"contrarian_piercing_stoch", &contrarian_piercing_stoch, 0.0},
    {"td_absolute_retracement", &td_absolute_retracement, 0.0},
    {"td_lines", &td_lines, 0.0},
    {"td_moving_average_1", &td_moving_average_1, 0.0, true},
    {"td_moving_average_2", &td_moving_average_2, 0.0, true},
    {"td_sequential", &td_sequential, 0.0},
    {"td_combo", &td_combo, 0.0},
    {"oliver_msa", &oliver_msa, 0.0},
    {"oliver_aged_zero_cross", &oliver_aged_zero_cross, 0.0},
    {"oliver_dual_confirm", &oliver_dual_confirm, 0.0},
    {"break_retest", &break_retest, 0.0},
    {"sr_levels", &sr_levels, 0.0},
    {"trend_pullback", &trend_pullback, 0.0, true},
    // combinations — ETF gate sweep sane rows (2026-12-01), testing-only.
    // Each name is "<base>+g_<gate>"; see strategies/combinations.cpp.
    {"contrarian_dual_bbands+g_rsi_level_35", &combo_contrarian_dual_bbands__rsi_level_35, 0.0},
    {"contrarian_rsi_cross+g_contrarian_rsi_cross", &combo_contrarian_rsi_cross__contrarian_rsi_cross, 0.0},
    {"contrarian_rsi_cross+g_contrarian_stochastic_cross", &combo_contrarian_rsi_cross__contrarian_stochastic_cross, 0.0},
    {"contrarian_rsi_cross+g_donchian_indicator", &combo_contrarian_rsi_cross__donchian_indicator, 0.0},
    {"contrarian_rsi_cross+g_elder_impulse_1", &combo_contrarian_rsi_cross__elder_impulse_1, 0.0},
    {"contrarian_rsi_cross+g_gri_index", &combo_contrarian_rsi_cross__gri_index, 0.0},
    {"contrarian_rsi_cross+g_ichimoku_cloud", &combo_contrarian_rsi_cross__ichimoku_cloud, 0.0},
    {"contrarian_rsi_cross+g_marubozu", &combo_contrarian_rsi_cross__marubozu, 0.0},
    {"contrarian_rsi_cross+g_mirror_2pct", &combo_contrarian_rsi_cross__mirror_2pct, 0.0},
    {"contrarian_rsi_cross+g_pattern_td_open", &combo_contrarian_rsi_cross__pattern_td_open, 0.0},
    {"contrarian_rsi_cross+g_rsi_close_100", &combo_contrarian_rsi_cross__rsi_close_100, 0.0},
    {"contrarian_rsi_cross+g_rsi_close_200", &combo_contrarian_rsi_cross__rsi_close_200, 0.0},
    {"contrarian_rsi_cross+g_rsi_close_50", &combo_contrarian_rsi_cross__rsi_close_50, 0.0},
    {"contrarian_rsi_cross+g_td_moving_average_1", &combo_contrarian_rsi_cross__td_moving_average_1, 0.0},
    {"contrarian_rsi_cross+g_tf7_ma", &combo_contrarian_rsi_cross__tf7_ma, 0.0},
    {"contrarian_stochastic_cross+g_contrarian_rsi_cross", &combo_contrarian_stochastic_cross__contrarian_rsi_cross, 0.0},
    {"contrarian_stochastic_cross+g_contrarian_stochastic_cross", &combo_contrarian_stochastic_cross__contrarian_stochastic_cross, 0.0},
    {"contrarian_stochastic_cross+g_donchian_indicator", &combo_contrarian_stochastic_cross__donchian_indicator, 0.0},
    {"contrarian_stochastic_cross+g_elder_impulse_1", &combo_contrarian_stochastic_cross__elder_impulse_1, 0.0},
    {"contrarian_stochastic_cross+g_gri_index", &combo_contrarian_stochastic_cross__gri_index, 0.0},
    {"contrarian_stochastic_cross+g_ichimoku_cloud", &combo_contrarian_stochastic_cross__ichimoku_cloud, 0.0},
    {"contrarian_stochastic_cross+g_marubozu", &combo_contrarian_stochastic_cross__marubozu, 0.0},
    {"contrarian_stochastic_cross+g_mirror_2pct", &combo_contrarian_stochastic_cross__mirror_2pct, 0.0},
    {"contrarian_stochastic_cross+g_pattern_td_open", &combo_contrarian_stochastic_cross__pattern_td_open, 0.0},
    {"contrarian_stochastic_cross+g_rsi_close_100", &combo_contrarian_stochastic_cross__rsi_close_100, 0.0},
    {"contrarian_stochastic_cross+g_rsi_close_200", &combo_contrarian_stochastic_cross__rsi_close_200, 0.0},
    {"contrarian_stochastic_cross+g_rsi_close_50", &combo_contrarian_stochastic_cross__rsi_close_50, 0.0},
    {"contrarian_stochastic_cross+g_td_moving_average_1", &combo_contrarian_stochastic_cross__td_moving_average_1, 0.0},
    {"contrarian_stochastic_cross+g_td_moving_average_2", &combo_contrarian_stochastic_cross__td_moving_average_2, 0.0},
    {"contrarian_stochastic_cross+g_tf7_ma", &combo_contrarian_stochastic_cross__tf7_ma, 0.0},
    {"donchian_indicator+g_contrarian_rsi_cross", &combo_donchian_indicator__contrarian_rsi_cross, 0.0},
    {"donchian_indicator+g_contrarian_stochastic_cross", &combo_donchian_indicator__contrarian_stochastic_cross, 0.0},
    {"donchian_indicator+g_donchian_indicator", &combo_donchian_indicator__donchian_indicator, 0.0},
    {"donchian_indicator+g_elder_impulse_1", &combo_donchian_indicator__elder_impulse_1, 0.0},
    {"donchian_indicator+g_ichimoku_cloud", &combo_donchian_indicator__ichimoku_cloud, 0.0},
    {"donchian_indicator+g_rsi_close_100", &combo_donchian_indicator__rsi_close_100, 0.0},
    {"donchian_indicator+g_rsi_close_200", &combo_donchian_indicator__rsi_close_200, 0.0},
    {"donchian_indicator+g_rsi_close_50", &combo_donchian_indicator__rsi_close_50, 0.0},
    {"donchian_indicator+g_td_moving_average_1", &combo_donchian_indicator__td_moving_average_1, 0.0},
    {"donchian_indicator+g_tf7_ma", &combo_donchian_indicator__tf7_ma, 0.0},
    {"ichimoku_cloud+g_contrarian_rsi_cross", &combo_ichimoku_cloud__contrarian_rsi_cross, 0.0},
    {"ichimoku_cloud+g_contrarian_stochastic_cross", &combo_ichimoku_cloud__contrarian_stochastic_cross, 0.0},
    {"ichimoku_cloud+g_donchian_indicator", &combo_ichimoku_cloud__donchian_indicator, 0.0},
    {"ichimoku_cloud+g_elder_impulse_1", &combo_ichimoku_cloud__elder_impulse_1, 0.0},
    {"ichimoku_cloud+g_gri_index", &combo_ichimoku_cloud__gri_index, 0.0},
    {"ichimoku_cloud+g_ichimoku_cloud", &combo_ichimoku_cloud__ichimoku_cloud, 0.0},
    {"ichimoku_cloud+g_pattern_td_open", &combo_ichimoku_cloud__pattern_td_open, 0.0},
    {"ichimoku_cloud+g_rsi_close_100", &combo_ichimoku_cloud__rsi_close_100, 0.0},
    {"ichimoku_cloud+g_rsi_close_200", &combo_ichimoku_cloud__rsi_close_200, 0.0},
    {"ichimoku_cloud+g_rsi_close_50", &combo_ichimoku_cloud__rsi_close_50, 0.0},
    {"ichimoku_cloud+g_td_moving_average_1", &combo_ichimoku_cloud__td_moving_average_1, 0.0},
    {"ichimoku_cloud+g_tf7_ma", &combo_ichimoku_cloud__tf7_ma, 0.0},
    {"pattern_td_open+g_contrarian_rsi_cross", &combo_pattern_td_open__contrarian_rsi_cross, 0.0},
    {"pattern_td_open+g_contrarian_stochastic_cross", &combo_pattern_td_open__contrarian_stochastic_cross, 0.0},
    {"pattern_td_open+g_donchian_indicator", &combo_pattern_td_open__donchian_indicator, 0.0},
    {"pattern_td_open+g_elder_impulse_1", &combo_pattern_td_open__elder_impulse_1, 0.0},
    {"pattern_td_open+g_gri_index", &combo_pattern_td_open__gri_index, 0.0},
    {"pattern_td_open+g_ichimoku_cloud", &combo_pattern_td_open__ichimoku_cloud, 0.0},
    {"pattern_td_open+g_pattern_marubozu", &combo_pattern_td_open__pattern_marubozu, 0.0},
    {"pattern_td_open+g_pattern_td_open", &combo_pattern_td_open__pattern_td_open, 0.0},
    {"pattern_td_open+g_rsi_close_100", &combo_pattern_td_open__rsi_close_100, 0.0},
    {"pattern_td_open+g_rsi_close_200", &combo_pattern_td_open__rsi_close_200, 0.0},
    {"pattern_td_open+g_rsi_close_50", &combo_pattern_td_open__rsi_close_50, 0.0},
    {"pattern_td_open+g_td_moving_average_1", &combo_pattern_td_open__td_moving_average_1, 0.0},
    {"pattern_td_open+g_tf12_vama", &combo_pattern_td_open__tf12_vama, 0.0},
    {"pattern_td_open+g_tf7_ma", &combo_pattern_td_open__tf7_ma, 0.0},
    {"rsi_close_50+g_elder_impulse_1", &combo_rsi_close_50__elder_impulse_1, 0.0},
    {"rsi_close_50+g_pattern_td_open", &combo_rsi_close_50__pattern_td_open, 0.0},
    {"rsi_close_50+g_rsi_close_100", &combo_rsi_close_50__rsi_close_100, 0.0},
    {"rsi_close_50+g_rsi_close_200", &combo_rsi_close_50__rsi_close_200, 0.0},
    {"rsi_close_50+g_rsi_close_50", &combo_rsi_close_50__rsi_close_50, 0.0},
    {"rsi_level_30+g_fibonacci_range", &combo_rsi_level_30__fibonacci_range, 0.0},
    {"rsi_level_35+g_contrarian_bbands", &combo_rsi_level_35__contrarian_bbands, 0.0},
    {"td_moving_average_1+g_contrarian_rsi_cross", &combo_td_moving_average_1__contrarian_rsi_cross, 0.0},
    {"td_moving_average_1+g_contrarian_stochastic_cross", &combo_td_moving_average_1__contrarian_stochastic_cross, 0.0},
    {"td_moving_average_1+g_donchian_indicator", &combo_td_moving_average_1__donchian_indicator, 0.0},
    {"td_moving_average_1+g_elder_impulse_1", &combo_td_moving_average_1__elder_impulse_1, 0.0},
    {"td_moving_average_1+g_ichimoku_cloud", &combo_td_moving_average_1__ichimoku_cloud, 0.0},
    {"td_moving_average_1+g_pattern_td_open", &combo_td_moving_average_1__pattern_td_open, 0.0},
    {"td_moving_average_1+g_rsi_close_100", &combo_td_moving_average_1__rsi_close_100, 0.0},
    {"td_moving_average_1+g_rsi_close_200", &combo_td_moving_average_1__rsi_close_200, 0.0},
    {"td_moving_average_1+g_rsi_close_50", &combo_td_moving_average_1__rsi_close_50, 0.0},
    {"td_moving_average_1+g_td_moving_average_1", &combo_td_moving_average_1__td_moving_average_1, 0.0},
    {"td_moving_average_1+g_tf7_ma", &combo_td_moving_average_1__tf7_ma, 0.0},
    {"tf12_vama+g_rsi_close_200", &combo_tf12_vama__rsi_close_200, 0.0},
    {"tf12_vama+g_tf12_vama", &combo_tf12_vama__tf12_vama, 0.0},
    {"tf7_ma+g_contrarian_rsi_cross", &combo_tf7_ma__contrarian_rsi_cross, 0.0},
    {"tf7_ma+g_contrarian_stochastic_cross", &combo_tf7_ma__contrarian_stochastic_cross, 0.0},
    {"tf7_ma+g_donchian_indicator", &combo_tf7_ma__donchian_indicator, 0.0},
    {"tf7_ma+g_elder_impulse_1", &combo_tf7_ma__elder_impulse_1, 0.0},
    {"tf7_ma+g_gri_index", &combo_tf7_ma__gri_index, 0.0},
    {"tf7_ma+g_ichimoku_cloud", &combo_tf7_ma__ichimoku_cloud, 0.0},
    {"tf7_ma+g_pattern_td_open", &combo_tf7_ma__pattern_td_open, 0.0},
    {"tf7_ma+g_rsi_close_100", &combo_tf7_ma__rsi_close_100, 0.0},
    {"tf7_ma+g_rsi_close_200", &combo_tf7_ma__rsi_close_200, 0.0},
    {"tf7_ma+g_rsi_close_50", &combo_tf7_ma__rsi_close_50, 0.0},
    {"tf7_ma+g_tf12_vama", &combo_tf7_ma__tf12_vama, 0.0},
    {"tf7_ma+g_tf7_ma", &combo_tf7_ma__tf7_ma, 0.0},

};

// ---------------------------------------------------------------------------
//  select_strategies — the run-time view of the registry. production
//  keeps only the flagged entries; an --only list (comma-separated
//  names, or "@file" for one name per line) restricts further, so in
//  production it intersects with the good set and can never pull a
//  non-good signal into a production run. Registry order is preserved.
//  Unknown names, an unreadable @file and an empty selection are
//  errors, reported before any data is loaded.
// ---------------------------------------------------------------------------
namespace {

std::vector<std::string> parse_only_names(const std::string& only_csv) {
    std::vector<std::string> names;
    const auto push = [&names](std::string tok) {
        const std::size_t b = tok.find_first_not_of(" \t\r\n");
        if (b == std::string::npos) return;
        const std::size_t e = tok.find_last_not_of(" \t\r\n");
        names.push_back(tok.substr(b, e - b + 1));
    };
    if (!only_csv.empty() && only_csv[0] == '@') {
        std::ifstream in(only_csv.substr(1));
        if (!in) {
            std::fprintf(stderr, "error: cannot read --only file: %s\n",
                         only_csv.c_str() + 1);
            std::exit(1);
        }
        std::string line;
        while (std::getline(in, line)) push(line);
    } else {
        std::string cur;
        for (const char c : only_csv) {
            if (c == ',') { push(cur); cur.clear(); }
            else cur += c;
        }
        push(cur);
    }
    return names;
}

}  // namespace

std::vector<Strategy> select_strategies(bool production,
                                        const std::string& only_csv) {
    const std::vector<std::string> names = parse_only_names(only_csv);
    for (const std::string& want : names) {
        bool known = false;
        for (const Strategy& s : STRATEGIES)
            if (want == s.name) { known = true; break; }
        if (!known) {
            std::fprintf(stderr, "error: unknown strategy in --only: %s\n",
                         want.c_str());
            std::exit(1);
        }
    }
    std::vector<Strategy> out;
    for (const Strategy& s : STRATEGIES) {
        if (production && !s.production) continue;
        if (!names.empty() &&
            std::find(names.begin(), names.end(), std::string(s.name)) ==
                names.end())
            continue;
        out.push_back(s);
    }
    if (out.empty()) {
        std::fprintf(stderr,
                     "error: no strategies selected%s\n",
                     production ? " (the --only names are not in the "
                                  "production set)"
                                : "");
        std::exit(1);
    }
    return out;
}
