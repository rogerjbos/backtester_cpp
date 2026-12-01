// ============================================================================
//  strategies.cpp — signal functions and the STRATEGIES registry.
//  (Counterpart of the Rust signals/trend_following.rs + strategy_config.rs.)
// ============================================================================

#include "strategies.h"

#include <cmath>
#include <cstddef>
#include <vector>

// ---------------------------------------------------------------------------
//  sma200_structure — a line-for-line port of the Rust version.
//
//  200-day SMA + market structure (Trading Momentum, after Weinstein /
//  O'Neil / Shannon). Structure is read off confirmed swing pivots
//  (fractal, SWING bars each side; a pivot at bar j is only known at bar
//  j + SWING, so there is a built-in confirmation lag and no lookahead):
//
//    uptrend   : last pivot high > prior pivot high AND
//                last pivot low  > prior pivot low      (HH + HL)
//    downtrend : mirror                                  (LH + LL)
//
//  Signals fire only on the bar structure FLIPS, not while it persists:
//    buy  — flip to uptrend   AND close > SMA(param)
//    sell — flip to downtrend AND close < SMA(param)
//  param = SMA length, default 200. Signals are written to bar i + 1.
// ---------------------------------------------------------------------------
BuySell sma200_structure(const Frame& df, double param) {
    const std::size_t len = df.size();
    BuySell out{std::vector<int>(len, 0), std::vector<int>(len, 0)};

    const std::size_t sma_len = param > 0.0 ? static_cast<std::size_t>(param) : 200;
    const std::size_t SWING = 5;
    const std::size_t warmup = sma_len + SWING + 1;
    if (len <= warmup) return out;

    const auto& high = df.high;
    const auto& low = df.low;
    const auto& close = df.close;
    auto at = [](const std::vector<double>& v, std::size_t i) {
        return i < v.size() ? v[i] : NAN_D;
    };

    // SMA(sma_len) on close; NaN until a full, clean window exists.
    std::vector<double> sma(len, NAN_D);
    double sum = 0.0;
    std::size_t valid = 0;
    for (std::size_t i = 0; i < len; ++i) {
        const double c = at(close, i);
        if (!std::isnan(c)) { sum += c; ++valid; }
        if (i >= sma_len) {
            const double o = at(close, i - sma_len);
            if (!std::isnan(o)) { sum -= o; --valid; }
        }
        if (i + 1 >= sma_len && valid == sma_len) sma[i] = sum / static_cast<double>(sma_len);
    }

    // Last two confirmed pivot highs / lows; structure: 1 up, -1 down, 0 none.
    double prev_ph = NAN_D, last_ph = NAN_D;
    double prev_pl = NAN_D, last_pl = NAN_D;
    int structure = 0;

    for (std::size_t i = warmup; i + 1 < len; ++i) {
        // Pivot centred at j becomes confirmable at bar i = j + SWING.
        const std::size_t j = i - SWING;
        const double hj = at(high, j);
        const double lj = at(low, j);

        bool is_ph = !std::isnan(hj);
        if (is_ph) {
            for (std::size_t k = j - SWING; k <= j + SWING; ++k) {
                if (k == j) continue;
                const double hk = at(high, k);
                // Ties go to the first occurrence (k < j disqualifies).
                if (std::isnan(hk) || hk > hj || (hk == hj && k < j)) { is_ph = false; break; }
            }
        }
        bool is_pl = !std::isnan(lj);
        if (is_pl) {
            for (std::size_t k = j - SWING; k <= j + SWING; ++k) {
                if (k == j) continue;
                const double lk = at(low, k);
                if (std::isnan(lk) || lk < lj || (lk == lj && k < j)) { is_pl = false; break; }
            }
        }

        bool new_pivot = false;
        if (is_ph) { prev_ph = last_ph; last_ph = hj; new_pivot = true; }
        if (is_pl) { prev_pl = last_pl; last_pl = lj; new_pivot = true; }
        if (!new_pivot || std::isnan(prev_ph) || std::isnan(prev_pl)) continue;

        const bool up = last_ph > prev_ph && last_pl > prev_pl;
        const bool down = last_ph < prev_ph && last_pl < prev_pl;
        const int new_structure = up ? 1 : (down ? -1 : 0);

        const double c_i = at(close, i);
        const double s_i = sma[i];
        if (!std::isnan(c_i) && !std::isnan(s_i)) {
            if (new_structure == 1 && structure != 1 && c_i > s_i && out.buy[i] == 0)
                out.buy[i + 1] = 1;
            if (new_structure == -1 && structure != -1 && c_i < s_i && out.sell[i] == 0)
                out.sell[i + 1] = -1;
        }
        structure = new_structure;
    }
    return out;
}

// The registry. Adding a strategy later = write the function, add one line.
const std::vector<Strategy> STRATEGIES = {
    {"sma200_structure", &sma200_structure, 200.0},
};
