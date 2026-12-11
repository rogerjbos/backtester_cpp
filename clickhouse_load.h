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

// Intraday v1 (2026-12-07): load 5-minute bars for an explicit ticker
// list from equity.usd_5min (Tiingo IEX, regular session, raw unadjusted
// prices; ts stored as America/New_York wall time). Frame.date carries
// "YYYY-MM-DD HH:MM:SS" (NY). Tickers with fewer than min_bars bars are
// dropped with a printed notice. Data quality: data_quality_reason with
// apply_scale=false — structural and spike checks only; the scale/range
// checks and the factor-flip rebase are daily split-adjustment concepts
// and do not apply to raw intraday prices. Throws on connection errors;
// exits if PG is unset.
// bar_minutes = 60 (2026-12-07, --freq 60min) resamples the same table
// to clock-hour bars inside the query (GROUP BY symbol,
// toStartOfHour(ts); argMin open / max high / min low / argMax close /
// sum volume) and labels frames INTRADAY60; bar_minutes = 5 keeps the
// raw bars and the INTRADAY5 label.
std::vector<Frame> load_frames_intraday(const std::vector<std::string>& tickers,
                                        const std::string& host_which,
                                        std::size_t min_bars,
                                        int bar_minutes = 5);

// Every symbol present in equity.usd_5min, sorted — the resolution of
// `--tickers ALL` in --freq 5min mode (main.cpp expands the token before
// loading; daily mode has no equivalent and rejects ALL). Same
// connection pattern as the loaders: host via ch_host_for, user roger,
// password from the PG environment variable. Returns an empty vector
// when the table holds no symbols (main treats that as an error).
std::vector<std::string> intraday_all_tickers(const std::string& host_which);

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
