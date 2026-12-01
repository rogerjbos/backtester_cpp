// ============================================================================
//  clickhouse_load.h — the ClickHouse read path.
//  (Counterpart of the read side of the Rust src/clickhouse.rs.)
// ============================================================================
#pragma once

#include "backtester.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

// Load every ticker of a universe ("LC1", "Crypto", ...) from ClickHouse
// into Frames, one Frame per ticker, ordered by date. A combined name
// loads all its sub-batches — LC = LC1 + LC2, SC = SC1..SC4, MC = MC1 +
// MC2, Micro = Micro1..Micro6, Stocks = all fourteen batches (the Rust
// UniverseConfig::DEFINITIONS) — and every frame is labelled with the
// name as passed, so summary and score rows carry the combined label.
// host_which is "ace" (192.168.86.46, the default), "mini"
// (192.168.86.56), or a literal host.
// The password comes from the PG environment variable. Throws
// std::exception on connection/query errors; exits if PG is unset.
// `production` selects the Rust build_price_query variant: production
// lowers the minimum-history filter (equities 250 days, crypto 120) and
// adds a recency filter (data within the last year / 252 days, latest
// bar within 7 days of the table's newest); testing requires 1000 / 360
// days with no recency filter.
// `data_quality` (2026-11-16; no Rust counterpart) screens every loaded
// frame with data_quality_reason() and drops failing tickers before
// anything backtests them, printing the drop counts by reason and the
// first few names. --no-data-quality in main.cpp turns it off.
std::vector<Frame> load_frames_from_clickhouse(const std::string& univ,
                                               const std::string& host_which,
                                               bool production,
                                               bool data_quality);

// Insert score rows into the `strategy` table on BOTH servers (Ace and
// Mini), in batches of 1000 — the port of the Rust insert_score_dataframe.
// main.cpp calls this only on production runs (--production), mirroring
// the Rust backtester, where score() never runs in testing mode.
// Each row's date ("YYYY-MM-DD") is stored as epoch milliseconds of
// midnight America/New_York that day, as in the Rust code. A failure on
// one server is reported and does not stop the other. Exits if PG is unset.
void insert_scores(const std::vector<ScoreRow>& rows);

// Close prices for the portfolio backtest — the Rust binary's
// load_price_data_native: max(adjClose) per (date, symbol) from
// equity.usd FINAL for equities, max(close) per (date, baseCurrency)
// from equity.crypto FINAL for crypto. Returns date -> ticker -> close.
// With spike_guard (the default), each ticker's series first passes
// drop_isolated_spikes at factor 2 — isolated one-day prints are
// removed, so the sim never executes or marks at them. Throws
// std::exception on connection/query errors; exits if PG unset.
std::map<std::string, std::map<std::string, double>> load_close_prices(
    const std::vector<std::string>& tickers, bool crypto,
    const std::string& host_which, bool spike_guard = true);

// The portfolio binary's universe/sector ticker filter
// (load_universe_tickers): equity.univ joined with
// equity.fundamentals_list for the sector column, deduplicated per
// ticker by universe priority (LC, then MC, SC, Micro). The universe
// argument maps LC1/LC -> LC, MC1/MC -> MC, SC1/SC -> SC. Returns
// std::nullopt when no filter applies (Crypto, or an unmapped universe
// with no sector); otherwise the matching tickers, uppercased.
std::optional<std::vector<std::string>> load_universe_tickers(
    const std::string& universe, const std::string& sector,
    const std::string& host_which);
