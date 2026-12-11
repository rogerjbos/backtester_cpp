// ============================================================================
//  strategies/intraday.h — intraday v1 strategies (2026-12-07).
//
//  Written for 5-minute frames loaded by load_frames_intraday: Frame.date
//  carries "YYYY-MM-DD HH:MM:SS" (NY), so the calendar day is
//  date[i].substr(0, 10) and the time of day is date[i].substr(11, 5).
//  All three are TESTING-ONLY (registered without the production flag).
//  Signals follow the house convention: a signal decided at the close of
//  bar i is written to bar i + 1 and executes at that bar's open.
//  Designed to be run with --freq 5min --eod-flat: strategy-side position
//  state resets at each day boundary, matching the engine's forced flat.
// ============================================================================
#pragma once

#include "backtester.h"

// Opening-range breakout: range = high/low of the day's first 6 bars
// (30 min). Buy (signal at i+1) on the first later bar closing above the
// range high; sell on the first close back below the range high. No new
// entries decided on bars at/after 15:25 (last 30 min of the session).
// param is unused (the range length is fixed at 6 bars); registry passes 30.
BuySell opening_range_breakout_30(const Frame& df, double param);

// VWAP mean reversion: session VWAP accumulated within each day from the
// frame's own bars (typical price x volume). Buy when the close crosses
// down through (1 - band) x VWAP, band = param percent (registry 0.5);
// sell when the close returns to >= VWAP.
BuySell vwap_reversion(const Frame& df, double param);

// EMA cross: EMA9 crossing above EMA21 buys, crossing below sells
// (bar-count EMAs via sample.h's ema()). param unused.
BuySell ema_cross_9_21_5min(const Frame& df, double param);

// ---------------------------------------------------------------------------
// Published-support intraday strategies (added 2026-12-08).
// Bar-index-to-clock-time mapping for a regular 78-bar 5-minute session
// (bar indices are day-relative, bar 0 is the day's first bar):
//   bar 0  = 09:30 bar (its open is the session open)
//   bar 5  = 09:55 bar; its close ends the first 30 minutes
//   bar 11 = 10:25 bar; its close ends the first hour
//   bar 12 = 10:30 bar
//   bar 72 = 15:30 bar; its open starts the last half hour
//   bar 77 = 15:55 bar, the session's last bar
// House signal convention (as in v1 above): a signal decided at the close
// of bar i is written to bar i + 1 and executes at that bar's open. Where a
// rule below names an entry bar directly, the signal is written to that bar
// and executes at its open (the decision uses only earlier bars' data).
// ---------------------------------------------------------------------------

// Opening-range breakout, 15-minute range: identical rules to
// opening_range_breakout_30 except the range is the high/low of the day's
// first 3 bars. Buy on the first later close above the range high; sell on
// the first close back below it; no entries decided at/after 15:25.
// param is unused (the range length is fixed at 3 bars); registry passes 15.
BuySell opening_range_breakout_15(const Frame& df, double param);

// Gao, Han, Li & Zhou (2018) intraday momentum: the first half-hour return
// r = close of bar 5 / open of bar 0 - 1 predicts the last half-hour's
// return. Enter at bar 72 (15:30, executes at that bar's open): buy if
// r > 0, sell if r < 0 (a sell while flat opens a short in base mode; the
// long-only variant simply skips negative-r days). No exit signal — the
// position is closed by the run's --eod-flat at the last bar's close.
// Days without a bar 72 (shortened sessions) are skipped. param unused.
BuySell gao_intraday_momentum(const Frame& df, double param);

// VWAP trend: session VWAP accumulated exactly as in vwap_reversion
// (typical price x volume, reset each day). Buy when a bar's close crosses
// from at-or-below VWAP to above VWAP; sell on a cross from at-or-above
// VWAP to below. Crosses only — every cross emits a signal, regardless of
// any position state. param unused.
BuySell vwap_trend(const Frame& df, double param);

// Time-of-day, first-hour momentum: direction = sign of the first hour's
// return, close of bar 11 / open of bar 0 - 1. Decided at the close of
// bar 11, so the signal is written to bar 12 (10:30) and executes at that
// bar's open: buy if positive, sell if negative. No exit signal — held to
// the close via --eod-flat. Days without a bar 12 are skipped. param unused.
BuySell tod_first_hour_momentum(const Frame& df, double param);

// Time-of-day, last-half-hour drift: buy at bar 72 (15:30, executes at
// that bar's open) every day unconditionally; no exit signal — closed by
// --eod-flat. Isolates the closing half-hour's average move. Days without
// a bar 72 are skipped. param unused.
BuySell tod_last_half_hour_long(const Frame& df, double param);
