// ============================================================================
//  strategies/demark.h — Tom DeMark strategies.
//  (New module, 2026-11-16: ported from Rust sources supplied by Roger —
//  Real Vision "DeMark Indicators" material: DITD_03 TD Lines, DITD_04 TD
//  moving averages, DITD_05 TD Absolute Retracement, DITM_06 TD Sequential
//  and Combo. There is no demark.rs in the cloned repo; these arrived as
//  standalone pastes, so this module has no Rust-file counterpart.)
// ============================================================================
#pragma once

#include "backtester.h"

// TD Absolute Retracement: the last `param` bars' (default 252) high and
// low are multiplied by the Fib ratios themselves (not the range); a bar
// whose low pierces a support level for the first time and closes back
// above it, up on the day, is a buy. Mirror against resistance.
BuySell td_absolute_retracement(const Frame& df, double param);

// TD Sequential: shared 9-bar setup, then a 13-bar countdown
// (close vs the low/high 2 bars back), with the bar-13 qualifier against
// the countdown bar-8 close.
BuySell td_sequential(const Frame& df, double param);

// TD Combo: same setup; the countdown bars must satisfy all four of
// DeMark's conditions. 13 of them is the exhaustion signal.
BuySell td_combo(const Frame& df, double param);

// TD Lines: supply/demand lines through the two most recent TD points
// (Level `param`, default 1); a qualified breakout confirmed on the next
// bar is the signal.
BuySell td_lines(const Frame& df, double param);
