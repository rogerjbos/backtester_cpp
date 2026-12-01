// ============================================================================
//  strategies/other.h — strategies that fit no existing module.
//  (New module, 2026-11-16: ported from standalone Rust pastes supplied by
//  Roger — J. Michael Oliver's Momentum Structural Analysis and Dave
//  Floyd's support/resistance work. No Rust-file counterpart in the repo.)
// ============================================================================
#pragma once

#include "backtester.h"

// Oliver MSA: price as a deviation from its long-term MA (param,
// default 252); a trend breaks only when momentum falls through a flat
// "shelf" of recent extremes that sits well above the prior structure's
// extreme (rising pillars). Mirror for buys.
BuySell oliver_msa(const Frame& df, double param);

// Oliver "return to the mean": sell when momentum crosses below zero
// after an aged run above it (param bars, default 504); mirror buy
// after an aged run below. The MA lookback is fixed at 252.
BuySell oliver_aged_zero_cross(const Frame& df, double param);

// Oliver dual confirmation: the oliver_msa structural break must occur
// on BOTH the 252-bar and the 756-bar momentum curves at the same bar.
BuySell oliver_dual_confirm(const Frame& df, double param);

// Floyd break-and-retest: after a close breaks the rolling channel
// (param, default 60), a pullback that pierces the broken level but
// closes back on the breakout side within 20 bars is the signal.
BuySell break_retest(const Frame& df, double param);

// Floyd "objective" S/R levels, approximated by a rolling channel
// (param, default 60): fade a pierce-and-hold at the channel edge, with
// a 20-MA slope filter and a neutral, turning stochastic. Counter-trend
// trades only at param >= 120.
BuySell sr_levels(const Frame& df, double param);
