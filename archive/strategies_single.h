// ============================================================================
//  strategies.h — strategy declarations and the registry.
//  (Counterpart of the Rust signals modules + strategy_config.rs.)
// ============================================================================
#pragma once

#include "backtester.h"

// 200-day SMA + market structure. See strategies.cpp for the full notes.
BuySell sma200_structure(const Frame& df, double param);

// The registry — the C++ counterpart of strategy_config.rs. Adding a
// strategy = write the function, declare it above, add one line to
// STRATEGIES in strategies.cpp.
extern const std::vector<Strategy> STRATEGIES;
