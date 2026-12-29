#pragma once

#include "flow/decimal.hpp"
#include "flow/error.hpp"

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

/// What the service answers. Text such as a side, a kind or a reason is kept as it came, since new
/// values can be added.
namespace flow {

/// Origin of an answer. `calculation` is none for observed data.
struct Meta {
  std::string request_id;
  std::int64_t generated_ms = 0;
  std::string source;
  std::optional<std::string> calculation;
};

/// The times t with from_ms <= t < to_ms.
struct Window {
  std::int64_t from_ms = 0;
  std::int64_t to_ms = 0;

  [[nodiscard]] bool contains(std::int64_t ms) const {
    return from_ms <= ms && ms < to_ms;
  }
};

/// A part [from_ms, to_ms) of the window without data. It is never a zero.
struct Gap {
  std::int64_t from_ms = 0;
  std::int64_t to_ms = 0;
  std::string reason;
};

/// A kind of event that Flow did not look for in the part [from_ms, to_ms) of the window.
struct Unexamined {
  std::string kind;
  std::int64_t from_ms = 0;
  std::int64_t to_ms = 0;
  /// Such as not_applied or no_level. Other values can be added.
  std::string reason;
};

/// What is missing. No rows and complete is a quiet market; no rows and a gap is not known.
struct Coverage {
  std::string dataset;
  bool complete = false;
  std::optional<std::int64_t> through_ms;
  std::vector<Gap> gaps;
  /// Only in the events of one market: the kinds that Flow did not look for, also when `complete`
  /// is true. Empty is that it looked for all. None is that it does not say.
  std::optional<std::vector<Unexamined>> not_examined;
};

/// One market of the catalog. `dex` is empty for the main list of the venue.
struct Market {
  std::string market;
  std::string kind;
  std::string dex;
  std::string base;
  std::string quote;
  std::int64_t size_decimals = 0;
  bool delisted = false;
};

/// One print. `side` is what the venue publishes and does not say who took liquidity.
struct Trade {
  std::int64_t event_ms = 0;
  std::int64_t received_ms = 0;
  std::int64_t trade_id = 0;
  std::string side;
  Decimal price;
  Decimal size;
};

/// One level of a book. `orders` is none when it was not kept.
struct Level {
  Decimal price;
  Decimal size;
  std::optional<std::int64_t> orders;
};

/// One recorded book. Two of them do not say what happened in between.
struct Book {
  std::int64_t event_ms = 0;
  std::int64_t received_ms = 0;
  std::vector<Level> bids;
  std::vector<Level> asks;
};

/// One sample. A measure that is none has its reason in `unavailable`. A zero was observed.
struct Context {
  std::int64_t received_ms = 0;
  std::optional<Decimal> mark;
  std::optional<Decimal> oracle;
  std::optional<Decimal> open_interest;
  std::optional<Decimal> funding_hourly;
  std::optional<Decimal> volume_24h;
  std::map<std::string, std::string> unavailable;
};

/// One candle [open_ms, close_ms). `partial` says that a part was not recorded.
struct Candle {
  std::int64_t open_ms = 0;
  std::int64_t close_ms = 0;
  Decimal open;
  Decimal high;
  Decimal low;
  Decimal close;
  Decimal volume;
  Decimal volume_quote;
  std::int64_t trades = 0;
  bool partial = false;
};

/// One settlement. The rate is a fraction for one hour: 0.0000125 is 0.00125%.
struct Funding {
  std::int64_t event_ms = 0;
  Decimal rate_hourly;
  std::optional<Decimal> premium;
};

/// One event found by a rule. Before `known_ms` nobody could know it.
///
/// A value of `metrics` is a decimal or a word, such as buy in reported_side. Use `Decimal::parse`
/// only on a measure that you know.
struct Event {
  std::string id;
  std::string market;
  std::string kind;
  std::string rule;
  std::string state;
  std::int64_t start_ms = 0;
  std::int64_t end_ms = 0;
  std::int64_t known_ms = 0;
  std::map<std::string, std::string> parameters;
  std::map<std::string, std::string> metrics;
};

/// The catalog. `catalog_ms` is the time of the list of the venue.
struct MarketList {
  Meta meta;
  std::int64_t catalog_ms = 0;
  std::vector<Market> markets;
  Limits limits;
};

/// What Flow recorded of one market: trades, book and contexts. Candles, funding and events say
/// theirs in their own answer.
struct CoverageReport {
  Meta meta;
  std::string market;
  Window window;
  std::vector<Coverage> datasets;
  Limits limits;
};

/// One event with its origin.
struct EventAnswer {
  Meta meta;
  Event event;
  Limits limits;
};

/// One page of a list. Only `next_cursor` none is the end: a page can have no rows.
///
/// `coverage` is of the whole window in every page. Rows inside a gap are real, but there can be
/// more. `market` is none in a list of events. `withheld` is only for events: how many of this
/// page a data quality decision holds back.
template <class T> struct Page {
  Meta meta;
  std::optional<std::string> market;
  Window window;
  Coverage coverage;
  std::vector<T> rows;
  std::optional<std::string> next_cursor;
  std::optional<std::int64_t> withheld;
  Limits limits;
};

/// Whole UTC milliseconds, rounded down.
template <class Duration> [[nodiscard]] std::int64_t to_ms(std::chrono::sys_time<Duration> moment) {
  return std::chrono::floor<std::chrono::milliseconds>(moment).time_since_epoch().count();
}

/// The moment of a time in UTC milliseconds.
[[nodiscard]] inline std::chrono::sys_time<std::chrono::milliseconds> from_ms(std::int64_t ms) {
  return std::chrono::sys_time<std::chrono::milliseconds>(std::chrono::milliseconds(ms));
}

} // namespace flow
