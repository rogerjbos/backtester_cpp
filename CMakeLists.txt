# Backtester (C++ port) — one binary, split into modules that mirror the
# Rust project layout:
#
#   backtester.h/.cpp       types + engine        (Rust lib.rs)
#   strategies/             one file per Rust signals module
#                           (trend_following, technical, bots, mfpr)
#                           + demark, other (standalone Rust pastes, 2026-11-16)
#                           + proprietary (the "good" verdict set; gitignored)
#                           + registry.cpp          (Rust strategy_config.rs)
#   portfolio.h/.cpp        portfolio backtest    (Rust portfolio_backtest.rs
#                                                + portfolio_accounting.rs)
#   clickhouse_load.h/.cpp  ClickHouse read path  (Rust clickhouse.rs)
#   main.cpp                entry point           (Rust main.rs)
#
# Setup (once):
#   cmake -B build -S .
#   cmake --build build -j
# clickhouse-cpp is fetched and pinned by FetchContent below — no manual
# clone needed. WITH_OPENSSL is off: the home servers are plain LAN
# connections, same as the Rust client's HTTP setup. (Turning it on needs
# OpenSSL dev files, e.g. `brew install openssl`, and is only needed for
# TLS endpoints such as ClickHouse Cloud.)
#
# Run:
#   ./build/backtester                                   synthetic demo
#   ./build/backtester --write-demo                      demo series as CSV
#   PG=<password> ./build/backtester --ch-universe LC1
#   PG=<password> ./build/backtester --ch-universe Crypto --host mini

cmake_minimum_required(VERSION 3.20)
project(backtester_cpp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

include(FetchContent)
set(WITH_OPENSSL OFF CACHE BOOL "clickhouse-cpp: no TLS for LAN servers" FORCE)
FetchContent_Declare(
  clickhouse-cpp
  GIT_REPOSITORY https://github.com/ClickHouse/clickhouse-cpp.git
  GIT_TAG v2.6.2
)
FetchContent_MakeAvailable(clickhouse-cpp)

# tabulate: header-only pretty tables for the results output.
FetchContent_Declare(
  tabulate
  GIT_REPOSITORY https://github.com/p-ranav/tabulate.git
  GIT_TAG v2.2
)
FetchContent_MakeAvailable(tabulate)

add_executable(backtester
  main.cpp
  backtester.cpp
  portfolio.cpp
  clickhouse_load.cpp
  strategies/registry.cpp
  strategies/combinations.cpp
  strategies/sample.cpp
  strategies/trend_following.cpp
  strategies/technical.cpp
  strategies/bots.cpp
  strategies/mfpr.cpp
  strategies/demark.cpp
  strategies/intraday.cpp
  strategies/other.cpp
  strategies/proprietary.cpp
  strategies/private.cpp
  
)
# So the files under strategies/ can #include "backtester.h" plainly.
target_include_directories(backtester PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(backtester PRIVATE -Wall -Wextra)
target_link_libraries(backtester PRIVATE clickhouse-cpp-lib tabulate::tabulate)
target_sources(backtester PRIVATE strategies/private.cpp)
