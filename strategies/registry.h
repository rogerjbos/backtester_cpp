// ============================================================================
//  strategies/registry.h — the STRATEGIES registry.
//  (Counterpart of the Rust strategy_config.rs.)
//
//  Adding a strategy = define it in one of the module files in this
//  folder (trend_following, technical, bots, mfpr), declare it in that
//  module's header, and add one line to STRATEGIES in registry.cpp.
//  A strategy whose implementation lives in proprietary.cpp also gets
//  the fourth field, true — that flag is what a production run uses
//  to select the verdict-good set (see select_strategies below).
// ============================================================================
#pragma once

#include <string>
#include <vector>

#include "backtester.h"

extern const std::vector<Strategy> STRATEGIES;

// Strategy selection for a run (2026-11-16). production=true keeps
// only the entries flagged production in STRATEGIES (the verdict-good
// set in proprietary.cpp). only_csv further restricts to a
// comma-separated list of strategy names, or "@file" to read names
// from a file (one per line) — the handful being refactored. Unknown
// names and empty selections are fatal errors, reported before any
// data is loaded.
std::vector<Strategy> select_strategies(bool production,
                                        const std::string& only_csv);
