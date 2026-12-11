#!/usr/bin/env python3
# tiingo_5min_etl.py — load Tiingo IEX 5-minute bars into ClickHouse.
#
# Table: equity.usd_5min on Ace and Mini.
#   symbol String, ts DateTime64(3, 'America/New_York'),
#   open/high/low/close/volume Float64, MergeTree ORDER BY (symbol, ts).
#
# TIMESTAMP CONVENTION: ts is stored as New York wall time. Tiingo returns
# UTC timestamps; this script converts each bar to America/New_York before
# insert, and the column's timezone makes ClickHouse render it back as NY
# time, so the C++ loader's formatDateTime() yields "YYYY-MM-DD HH:MM:SS"
# in NY time with no further conversion.
#
# Source: Tiingo IEX (regular session only, 09:30-16:00 ET, 78 bars/day;
# unadjusted prices; IEX-exchange trades only). History starts 2017-01-01
# (Jan 2017 probed full-density: 21 trading days x 78 bars; 2018-2020
# likewise full; 2015-2016 return zero bars).
#
# Two vendor quirks handled here, at load time:
#  - The IEX endpoint returns NO volume field unless the request carries
#    &columns=open,high,low,close,volume — without it every bar's volume
#    silently defaults to 0 (found on the first load, 2026-12-07).
#  - A small number of bars (1,335 of SPY's ~200k, all in 2018) are
#    internally inconsistent — close outside [low, high] — and bars with
#    no IEX trades carry null prices. Both kinds are SKIPPED here and
#    counted in the log, so the table only holds well-formed bars and
#    the C++ loader's structural screen passes.
#
# Idempotent / resumable: work is chunked by (ticker, month). At startup
# the script reads per-(symbol, month) row counts from each server; a
# month is skipped only when BOTH servers hold the same non-zero count
# for it. Otherwise the month is re-fetched, deleted on both servers
# (mutations_sync=2), and re-inserted. The current month is always
# re-fetched and replaced. A 429 from Tiingo stops the run immediately;
# re-running resumes where it left off.
#
# Run on the Mini (PG and TIINGO_API_KEY come from ~/.zshrc):
#   zsh -ic "/usr/bin/python3 ~/R_HOME/tiingo_5min_etl.py"
import base64
import calendar
import json
import os
import sys
import time
import urllib.request
import urllib.error
from datetime import date
from zoneinfo import ZoneInfo

NY = ZoneInfo("America/New_York")
UTC = ZoneInfo("UTC")

TICKERS = ["SPY", "QQQ", "DIA", "IWM", "XLK", "XLF", "XLE", "XLV", "SMH",
           "GLD", "SLV", "TLT", "HYG", "EEM",
           "TSLA", "NVDA", "AAPL", "META"]
START = date(2017, 1, 1)
SERVERS = {  # name -> list of hosts to try (LAN first, Tailscale fallback)
    "mini": ["192.168.86.56", "100.103.8.95"],
    "ace": ["192.168.86.46", "100.105.69.108"],
}
DDL = ("CREATE TABLE IF NOT EXISTS equity.usd_5min ("
       "symbol String, ts DateTime64(3, 'America/New_York'), "
       "open Float64, high Float64, low Float64, close Float64, "
       "volume Float64) ENGINE = MergeTree ORDER BY (symbol, ts)")

PG = os.environ.get("PG")
KEY = os.environ.get("TIINGO_API_KEY")
if not PG or not KEY:
    print("PG and/or TIINGO_API_KEY not set — run via zsh -ic so ~/.zshrc is loaded")
    sys.exit(1)
AUTH = "Basic " + base64.b64encode(f"roger:{PG}".encode()).decode()


def ch(host, query, data=None):
    url = f"http://{host}:8123/?database=equity"
    body = data if data is not None else query.encode()
    if data is not None:
        url += "&query=" + urllib.request.quote(query)
    req = urllib.request.Request(url, data=body,
                                 headers={"Authorization": AUTH})
    with urllib.request.urlopen(req, timeout=120) as r:
        return r.read().decode()


def pick_hosts():
    live = {}
    for name, hosts in SERVERS.items():
        for h in hosts:
            try:
                if ch(h, "SELECT 1").strip() == "1":
                    live[name] = h
                    print(f"[ch] {name} reachable at {h}")
                    break
            except Exception as e:
                print(f"[ch] {name} at {h}: {type(e).__name__}")
        if name not in live:
            print(f"[ch] WARNING: {name} unreachable — will be skipped this run")
    return live


def month_counts(host):
    out = {}
    txt = ch(host, "SELECT symbol, toYYYYMM(ts), count() FROM equity.usd_5min "
                   "GROUP BY symbol, toYYYYMM(ts) FORMAT TSV")
    for line in txt.strip().splitlines():
        if not line:
            continue
        sym, ym, cnt = line.split("\t")
        out[(sym, int(ym))] = int(cnt)
    return out


def fetch_month(ticker, y, m):
    last = calendar.monthrange(y, m)[1]
    url = (f"https://api.tiingo.com/iex/{ticker}/prices"
           f"?startDate={y}-{m:02d}-01&endDate={y}-{m:02d}-{last:02d}"
           f"&resampleFreq=5min&format=json"
           f"&columns=open,high,low,close,volume")
    req = urllib.request.Request(
        url, headers={"Authorization": f"Token {KEY}",
                      "Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=120) as r:
        return json.loads(r.read())


def main():
    live = pick_hosts()
    if not live:
        print("No ClickHouse server reachable — nothing to do.")
        return 1
    for name, h in live.items():
        ch(h, DDL)
        print(f"[ch] {name}: table equity.usd_5min ready")
    counts = {name: month_counts(h) for name, h in live.items()}

    today = date.today()
    months = []
    y, m = START.year, START.month
    while (y, m) <= (today.year, today.month):
        months.append((y, m))
        y, m = (y + 1, 1) if m == 12 else (y, m + 1)

    total_rows = 0
    done = skipped = 0
    for ticker in TICKERS:
        for (y, m) in months:
            ym = y * 100 + m
            is_current = (y, m) == (today.year, today.month)
            have = [counts[name].get((ticker, ym), 0) for name in live]
            if not is_current and len(set(have)) == 1 and have[0] > 0:
                skipped += 1
                continue
            try:
                bars = fetch_month(ticker, y, m)
            except urllib.error.HTTPError as e:
                if e.code == 429:
                    print(f"[tiingo] 429 rate limit at {ticker} {y}-{m:02d} "
                          f"— STOPPING. done={done} skipped={skipped}. "
                          f"Re-run to resume.")
                    return 2
                print(f"[tiingo] HTTP {e.code} {ticker} {y}-{m:02d}: {e}")
                return 2
            rows = []
            n_bad = 0
            for b in bars:
                o, h, l, c, v = (b.get("open"), b.get("high"), b.get("low"),
                                 b.get("close"), b.get("volume"))
                if (o is None or h is None or l is None or c is None
                        or v is None or o <= 0 or h <= 0 or l <= 0 or c <= 0
                        or h < max(o, c) or l > min(o, c) or h < l):
                    n_bad += 1  # vendor-inconsistent or empty bar: skip
                    continue
                ts_utc = b["date"].replace("T", " ").replace(".000Z", "")
                dt = (time.strptime(ts_utc, "%Y-%m-%d %H:%M:%S"))
                import datetime as _dt
                aware = _dt.datetime(*dt[:6], tzinfo=UTC).astimezone(NY)
                rows.append({
                    "symbol": ticker,
                    "ts": aware.strftime("%Y-%m-%d %H:%M:%S.000"),
                    "open": b["open"], "high": b["high"], "low": b["low"],
                    "close": b["close"], "volume": b["volume"],
                })
            if n_bad:
                print(f"[load] {ticker} {y}-{m:02d}: skipped {n_bad} "
                      f"vendor-inconsistent/empty bars", flush=True)
            payload = "\n".join(json.dumps(r) for r in rows).encode()
            for name, h in live.items():
                ch(h, f"ALTER TABLE equity.usd_5min DELETE WHERE symbol = "
                      f"'{ticker}' AND toYYYYMM(ts) = {ym} "
                      f"SETTINGS mutations_sync = 2")
                if rows:
                    ch(h, "INSERT INTO equity.usd_5min FORMAT JSONEachRow",
                       data=payload)
                counts[name][(ticker, ym)] = len(rows)
            total_rows += len(rows)
            done += 1
            print(f"[load] {ticker} {y}-{m:02d}: {len(rows)} bars "
                  f"(months done {done}, skipped {skipped})", flush=True)
            time.sleep(0.3)
    print(f"[done] inserted {total_rows} rows over {done} months; "
          f"{skipped} months already present on all live servers")
    return 0


if __name__ == "__main__":
    sys.exit(main())
