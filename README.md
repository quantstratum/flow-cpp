[![License](https://img.shields.io/badge/license-MIT-blue)](./LICENSE)
[![Version](https://img.shields.io/github/v/tag/quantstratum/flow-cpp?label=version)](https://github.com/quantstratum/flow-cpp/tags)
[![Flow API](https://img.shields.io/badge/flow%20api-v1%20draft%205-purple)](./CONTRACT)
[![C++](https://img.shields.io/badge/C%2B%2B-23-blue)](#installation)
[![Stars](https://img.shields.io/github/stars/quantstratum/flow-cpp.svg)](https://github.com/quantstratum/flow-cpp/stargazers)
[![Issues](https://img.shields.io/github/issues/quantstratum/flow-cpp.svg)](https://github.com/quantstratum/flow-cpp/issues)
[![PRs](https://img.shields.io/github/issues-pr/quantstratum/flow-cpp.svg)](https://github.com/quantstratum/flow-cpp/pulls)
[![Flow](https://img.shields.io/badge/live-flow.quantstratum.com-brightgreen)](https://flow.quantstratum.com)

# flow-cpp

Official ISO C++23 client library for the data API of [QuantStratum Flow](https://flow.quantstratum.com), the order flow and market microstructure terminal for Hyperliquid.

`flow-cpp` gives typed and exact access to what Flow records and computes: **trades**, **order books**, **market contexts**, **candles**, **funding** and **market events** over REST, and **live trades and books** over one WebSocket. Prices, sizes and rates are exact decimals and never a float, and every answer says what is missing.

> **Status: draft.** The data API is built and tested, and it is not open yet: no customer has a key and there is no opening date. The client is ready for that day, and its interface can change until then.

It is read only. There are no orders, wallets, signing or paper trading.

## Service Compatibility

The contract of the service is pinned by its commit in [`CONTRACT`](./CONTRACT). Its 56 examples of REST, of retries and of the stream are in [`tests/fixtures`](./tests/fixtures), and the tests run them all.

| `flow-cpp` | Flow API | Contract | REST | Stream |
|---|---|---|---|---|
| `0.1.x` | `v1` | Draft 5 | 9 operations | `trades` and `book` |

## Key Features

- **The whole data API**: the nine operations of REST, with lists that follow their cursor to the end, and the live stream with its order, its resume and its new connections.
- **Exact numbers**: `flow::Decimal` keeps the digits of the service: `to_string` gives them, `Decimal::parse` reads them and the operators compare by value. There is no way in or out through a `double`.
- **Honest about missing data**: `coverage` says which parts of a window Flow does not know. A measure without a value is `std::nullopt` with its reason in `unavailable`, never a zero.
- **Careful retries**: up to four attempts within one deadline. The service decides if an error can be tried again and how long to wait.
- **A stream that recovers alone**: the client checks the sequence of each message, asks for what it missed and connects again after a loss. It tells you when the data is old, and whether something was lost.
- **Strict reading**: an answer that breaks the contract is an error, never an empty list. A new field or a new value does not break the client.
- **The key stays private**: it travels only in a header over TLS, the client follows no redirect, and neither its text form nor an error shows it.
- **Errors as values**: every call gives `std::expected<T, flow::Error>`, where `Error` is a `std::variant`.
- **Plain loops**: a range `for` reads every page or follows the stream. Calls block, and a `std::stop_token` stops one from another thread, also while it waits.
- **Safe to share**: several threads can use one `FlowClient`. The tests also run with the address and undefined behaviour sanitizers.
- **Few dependencies**: libcurl for REST and WebSocket, and nlohmann/json, which is not in the public headers.

## Architecture

```mermaid
flowchart LR
    App["Your C++ service"] --> Client["FlowClient"]
    Client --> Rest["Reads and lists by page\n(retries, deadline, limits)"]
    Client --> Stream["Live stream\n(order, resume, new connections)"]
    Rest -->|"HTTPS GET /api/v1/*"| Flow["flow.quantstratum.com"]
    Stream -->|"WSS /api/v1/stream"| Flow
```

## Modules

| Header | What it has |
|---|---|
| `flow/flow.hpp` | Includes all the others |
| `flow/client.hpp` | `FlowClient`, `ClientOptions`, `RetryPolicy`, `ListOptions`, `PagedRead`, `Pages` |
| `flow/stream.hpp` | `Stream`, `Subscription`, `StreamMessage` and its types |
| `flow/models.hpp` | `Page`, `Trade`, `Book`, `Candle` and the other answers, `to_ms`, `from_ms` |
| `flow/decimal.hpp` | `Decimal` |
| `flow/error.hpp` | `Error` and its types, `Result`, `Limits` |
| `flow/transport.hpp` | `ApiKey`, and `Transport` to replace libcurl in a test |

## Endpoints & API Key

| Protocol | Address | Format | Key |
|---|---|---|---|
| **REST** | `https://flow.quantstratum.com/api/v1` | HTTPS, JSON, gzip | `Authorization: Bearer qsk_…` |
| **Stream** | `wss://flow.quantstratum.com/api/v1/stream` | WSS, one JSON object in each text frame | The same header in the opening |

A key is only for servers: a page in a browser cannot keep it secret. The examples read it from the environment variable `FLOW_API_KEY`. Do not write it in the code. Its permissions are `history:read`, `aggregates:read`, `events:read` and `ws:stream`, which opens the stream.

## Units & Data Model

| Concept | Form | Meaning |
|---|---|---|
| **Price, size, amount, rate** | Exact decimal, at most 38 digits | A rate is a fraction: `0.0000125` is 0.00125% |
| **Time** | Integer of UTC milliseconds | Its name ends in `_ms` |
| **Window** | `[from, to)` | The start is in it and the end is not |
| **Market** | Text with its case | `ETH`, `xyz:NVDA`, `spot:HYPE-USDC` |
| **Side** | Text of the venue | It does not say who took liquidity |
| **No value** | `std::nullopt` | The service does not know it. A zero was observed |

What the main types have:

| Type | Fields |
|---|---|
| `Trade` | `event_ms`, `received_ms`, `trade_id`, `side`, `price`, `size` |
| `Book` | `event_ms`, `received_ms`, `bids`, `asks` |
| `Level` | `price`, `size`, `orders` |
| `Context` | `received_ms`, `mark`, `oracle`, `open_interest`, `funding_hourly`, `volume_24h`, `unavailable` |
| `Candle` | `open_ms`, `close_ms`, `open`, `high`, `low`, `close`, `volume`, `volume_quote`, `trades`, `partial` |
| `Funding` | `event_ms`, `rate_hourly`, `premium` |
| `Event` | `id`, `market`, `kind`, `rule`, `state`, `start_ms`, `end_ms`, `known_ms`, `parameters`, `metrics` |
| `Market` | `market`, `kind`, `dex`, `base`, `quote`, `size_decimals`, `delisted` |
| `Page` | `meta`, `market`, `window`, `coverage`, `rows`, `next_cursor`, `withheld`, `limits` |
| `Coverage` | `dataset`, `complete`, `through_ms`, `gaps`, `not_examined` |
| `Unexamined` | `kind`, `from_ms`, `to_ms`, `reason` |
| `Limits` | `rate_limit`, `rate_remaining`, `rate_reset_s`, `quota_limit`, `quota_remaining`, `quota_reset_ms` |

`trade_id` alone is not unique in a market: compare it together with the time of the venue.

## Installation

It needs a C++23 compiler, CMake 3.25 or later and libcurl 8.14 or later. The package is not in a public registry yet: install it from its tag.

With CMake, from the repository:

```cmake
include(FetchContent)
FetchContent_Declare(
  flow
  GIT_REPOSITORY https://github.com/quantstratum/flow-cpp.git
  GIT_TAG v0.2.0
)
FetchContent_MakeAvailable(flow)

target_link_libraries(your_target PRIVATE flow::flow)
```

Or clone it and use `add_subdirectory(flow-cpp)`. There are no install or package rules yet.

| Dependency | Version | Where it comes from |
|---|---|---|
| libcurl | 8.14 or later, with WebSocket | The system. The SDK of macOS 27 and Debian 13 have 8.14, Ubuntu 26.04 has 8.18. Ubuntu 24.04 has 8.5, which is too old |
| nlohmann/json | 3.11 | The system, or else CMake downloads the release that `CMakeLists.txt` pins |

## Operations

| Operation | Endpoint | What it reads | Permission |
|---|---|---|---|
| `markets(delisted)` | `GET /markets` | Every market of the catalog | `history:read` |
| `coverage(market)` | `GET /coverage` | What Flow recorded of a market: trades, book and contexts | `history:read` |
| `trades(market)` | `GET /history/trades` | Recorded prints | `history:read` |
| `books(market)` | `GET /history/book` | Recorded books of up to 20 levels a side | `history:read` |
| `contexts(market)` | `GET /history/contexts` | Mark, oracle, open interest, funding and volume as they were | `history:read` |
| `candles(market, interval)` | `GET /history/candles` | Candles of 1m, 5m, 15m, 1h, 4h or 1d | `aggregates:read` |
| `funding(market)` | `GET /history/funding` | Settled funding of a perpetual | `history:read` |
| `events({.market, .kind})` | `GET /events` | Market events, from the newest to the oldest | `events:read` |
| `event(event_id)` | `GET /events/{id}` | One event at any age | `events:read` |

A list has `page()` for one page and `pages()` for every page. Lists take `from_ms`, `to_ms`, `limit` and `cursor`, as fields of `ListOptions`.

### Windows

Without a start or an end the service uses its default, and `window` in the answer says which one.

| Data | Default | Longest window | How far back | Ordered by |
|---|---|---|---|---|
| Trades | 15 min | 1 h | 24 h | `received_ms` |
| Books | 1 min | 15 min | 24 h | `received_ms` |
| Contexts | 24 h | 24 h | 6 days | `received_ms` |
| Candles | 240 candles | 1,500 candles and 91 days | The recording | `open_ms` |
| Funding | 7 days | 30 days | 30 days | `event_ms` |
| Events | 24 h | 24 h | 24 h | `known_ms` |
| Coverage | 24 h | 6 days | 6 days | `received_ms` |

Divide a longer period into windows: the end of one is the start of the next. The service rounds a window of candles out to whole candles.

### Pages and Missing Data

* Only a `next_cursor` of `std::nullopt` is the end of a list. A page can have no rows and still have a next one.
* No rows and `coverage.complete`: nothing happened. No rows and a gap: Flow does not know.
* Flow does not look for every kind of event in every market. In the events of one market, `coverage.not_examined` has the kinds that it did not look for, each with its part of the window and a reason, also when `complete` is true. An empty list means that it looked for all of them. Without a market it is `std::nullopt`, and the answer does not say.
* Rows inside a gap are real, but there can be more. Never fill a gap with zeros or with the last value.
* A cursor lasts one hour, and a list lasts six. After `cursor_expired` the client does not start again alone: ask again from the time of the last row that you kept, and leave out the rows that you have. Events go from the newest to the oldest, so for them move the end of the window.

## Quick Start

Each example takes the key from `FLOW_API_KEY` or gets a client that is already made.

### 1. Recorded Trades

```cpp
#include <flow/flow.hpp>

#include <chrono>
#include <cstdlib>
#include <iostream>

int main() {
  const char* key = std::getenv("FLOW_API_KEY");
  const auto flow = flow::FlowClient::create(key == nullptr ? "" : key);
  if (!flow) {
    std::cerr << to_string(flow.error()) << '\n';
    return 1;
  }

  const auto first = flow->trades("ETH", {.limit = 100}).page(); // one page of the default window
  if (first) {
    std::cout << first->rows.size() << " rows\n";
  }

  const auto hour_ago = flow::to_ms(std::chrono::system_clock::now() - std::chrono::hours(1));
  flow::Coverage coverage;
  for (const auto& page : flow->trades("ETH", {.from_ms = hour_ago}).pages()) { // every page
    if (!page) {
      std::cerr << to_string(page.error()) << '\n'; // an error is the last element
      return 1;
    }
    for (const auto& trade : page->rows) {
      std::cout << trade.received_ms << ' ' << trade.side << ' ' << trade.price.to_string() << ' '
                << trade.size.to_string() << '\n';
    }
    coverage = page->coverage; // each page has the one of the whole window
  }
  for (const auto& gap : coverage.gaps) {
    std::cout << "MISSING DATA " << gap.from_ms << ' ' << gap.to_ms << ' ' << gap.reason << '\n';
  }
}
```

### 2. Catalog, Coverage, Candles, Funding, Contexts and Events

```cpp
#include <flow/flow.hpp>

#include <iostream>

flow::Result<void> read_market(const flow::FlowClient& flow) {
  const auto catalog = flow.markets();
  if (!catalog) {
    return std::unexpected(catalog.error());
  }
  std::cout << catalog->markets.size() << " markets\n";

  const auto report = flow.coverage("ETH");
  if (!report) {
    return std::unexpected(report.error());
  }
  for (const auto& dataset : report->datasets) {
    std::cout << dataset.dataset << (dataset.complete ? " complete\n" : " with gaps\n");
  }

  const auto candles = flow.candles("ETH", "1h").page();
  if (!candles) {
    return std::unexpected(candles.error());
  }
  for (const auto& candle : candles->rows) {
    std::cout << candle.open_ms << ' ' << candle.close.to_string() << '\n';
  }

  const auto contexts = flow.contexts("ETH").page();
  if (!contexts) {
    return std::unexpected(contexts.error());
  }
  for (const auto& sample : contexts->rows) {
    if (!sample.open_interest && sample.unavailable.contains("open_interest")) {
      std::cout << "no open interest: " << sample.unavailable.at("open_interest") << '\n';
    }
  }

  for (const auto& page : flow.events({.market = "ETH"}).pages()) {
    if (!page) {
      return std::unexpected(page.error());
    }
    for (const auto& event : page->rows) {
      std::cout << event.known_ms << ' ' << event.kind << '\n';
    }
  }
  return {};
}
```

### 3. Live Trades and Books

```cpp
#include <flow/flow.hpp>

#include <iostream>
#include <variant>
#include <vector>

void follow(const flow::FlowClient& flow, const std::stop_token& stop) {
  std::vector<flow::Trade> last;
  auto stream = flow.stream({{flow::Channel::trades, "ETH"}, {flow::Channel::book, "ETH"}}, stop);
  for (const auto& message : stream) {
    if (!message) {
      std::cerr << to_string(message.error()) << '\n'; // an error is the last element
    } else if (const auto* all = std::get_if<flow::TradesSnapshot>(&*message)) {
      last = all->trades; // replaces what you had, and can be empty
    } else if (const auto* more = std::get_if<flow::TradesUpdate>(&*message)) {
      last.insert(last.end(), more->trades.begin(), more->trades.end());
    } else if (const auto* book = std::get_if<flow::BookUpdate>(&*message)) {
      std::cout << (book->book ? "a whole book\n" : "no present book\n"); // as in BookSnapshot
    } else if (const auto* gap = std::get_if<flow::StreamGap>(&*message)) {
      std::cout << "MISSING DATA from " << gap->from_ms << (gap->to_ms ? "\n" : ", and it lasts\n");
    } else if (const auto* lost = std::get_if<flow::Disconnected>(&*message)) {
      std::cout << "NOT LIVE. Next try in " << lost->retry_in_ms << " ms\n";
    } else if (const auto* back = std::get_if<flow::Resumed>(&*message)) {
      std::cout << back->market << " live again, and nothing was lost\n";
    } else if (const auto* refused = std::get_if<flow::Refused>(&*message)) {
      std::cout << refused->market << " refused: " << to_string(refused->error) << '\n';
    }
  }
}
```

### 4. Settings and Errors

```cpp
#include <flow/flow.hpp>

#include <chrono>
#include <iostream>
#include <string>
#include <variant>

int read_with_care(const std::string& key) {
  using namespace std::chrono_literals;
  const auto flow = flow::FlowClient::create(key, {.deadline = 20s, .retry = {.attempts = 2}});
  if (!flow) {
    return 1;
  }
  const auto page = flow->trades("ETH").page();
  if (page) {
    return 0;
  }
  if (const auto* api = std::get_if<flow::ApiError>(&page.error())) {
    std::cerr << api->status << ' ' << api->code.value_or("without a code") << '\n';
    if (api->retry_after_ms) {
      std::cerr << "wait " << *api->retry_after_ms << " ms\n";
    }
  } else {
    std::cerr << to_string(page.error()) << '\n'; // it never holds the key
  }
  return 1;
}
```

Two complete programs are in [`examples`](./examples): one reads the last hour of trades and the other follows a market live.

```sh
export FLOW_API_KEY=...
make build
./build/release/history
./build/release/live
```

## Live Stream

| Message | What it means |
|---|---|
| `TradesSnapshot` | The last prints. They replace all that you had, and there can be none |
| `TradesUpdate` | New prints. None is left out |
| `BookSnapshot` | The present book, or `std::nullopt` when there is none |
| `BookUpdate` | The whole book after a change. It replaces the one that you had. Some in between can be left out |
| `StreamGap` | A time that Flow did not see. While it lasts its `to_ms` is `std::nullopt`. Another one with the same `from_ms` has the end |
| `Disconnected` | The connection is lost, and the client tries again after `retry_in_ms`. What you have can be old |
| `Resumed` | After a loss, this subscription goes on and nothing was lost |
| `Refused` | The service does not take this subscription. The others go on |

* After a loss, each subscription gives `Resumed` or a new snapshot. With a snapshot, prints in between can be missing: read the recorded trades later.
* The first opening has the attempts and the deadline of a read. After it, the client connects again for as long as you read.
* A key that is not valid any more ends the stream with `ApiError` or `StreamClosed`. When every subscription is refused, the stream ends.
* The waits grow while the connections are short, since each opening counts in the quota. They start again from the shortest one after a connection that gave data for 30 seconds, the longest wait of the retry setting.
* Without any frame for 45 seconds the connection is lost. The client answers the pings itself.
* Read without long pauses. The service closes the connection of a slow reader, and then the client resumes.
* The list of subscriptions is fixed. For other markets open another stream. The service allows 20 streams in a connection and 3 connections in an account, and these limits can change.
* `next()` blocks. Give a `std::stop_token` to `stream` to stop it from another thread, or destroy the `Stream`.
* libcurl does not give the body of a refused opening. That `ApiError` has the status, `Retry-After` and the limits, but no `code`. A 429 with no quota left in the headers is final, and any other 429 is tried again.

## Errors, Retries & Limits

| Error | When |
|---|---|
| `ApiError` | The service refused the request or failed. It has `status`, `code`, `message`, `retryable`, `retry_after_ms`, `details`, `request_id`, `limits` |
| `ProtocolError` | A correct status with an answer that does not follow the contract |
| `TransportError` | The request got no complete answer |
| `DeadlineExceeded` | The total time of the read ran out, retries included |
| `StreamClosed` | The service closed the stream for good. 4401 is a key that is not valid any more |
| `InvalidArgument` | A wrong argument |

`to_string(error)` gives one line for a person or a log. A wrong argument is `InvalidArgument`, and nothing is sent. A call that a stop token ends gives `Cancelled`. Inside a stream an `ApiError` has the `status` 0.

| Code | HTTP | Tried again |
|---|---|---|
| `bad_request`, `cursor_invalid` | 400 | No |
| `unauthorized` | 401 | No |
| `forbidden` | 403 | No |
| `unknown_market`, `not_recorded`, `not_found` | 404 | No |
| `withheld` | 409 | No |
| `delisted_market`, `cursor_expired` | 410 | No |
| `window_too_large` | 413 | No |
| `not_ready` | 425 | Yes |
| `rate_limited` | 429 | Yes |
| `quota_exceeded` | 429 | No, until the next UTC day |
| `internal`, `unavailable`, `timeout` | 500, 503, 504 | Yes |

The wait is the one that the service asks for. Without one, it is a random wait that grows. The figures of a key come in `limits` with each answer: read them there and do not write them in your code.

### Settings

| Setting | Default | What it does |
|---|---|---|
| `base_url` | `flow::default_base_url` | Another address, for tests. It must use https, except on this machine |
| `deadline` | 60 s | Total time of one call, with its retries and waits |
| `retry` | `{.attempts = 4, .base = 500ms, .cap = 30s}` | Attempts in total and the bounds of the random wait |
| `max_body_bytes` | 32 MiB | Largest body after decompression |
| `transport` | libcurl | Another `flow::Transport`, for tests of REST. The stream always uses libcurl |

They are the fields of `flow::ClientOptions`, the second argument of `FlowClient::create`.

## Repository Layout

```text
flow-cpp/
├── include/flow/         # Public headers
│   ├── flow.hpp          # Includes all the others
│   ├── client.hpp        # FlowClient and the lists by page
│   ├── stream.hpp        # Live stream and its messages
│   ├── models.hpp        # Answers of the service
│   ├── decimal.hpp       # Exact decimal
│   ├── error.hpp         # Error and Result
│   └── transport.hpp     # Key, and a transport for tests
├── src/                  # Implementation
├── examples/             # history.cpp and live.cpp
├── tests/                # Tests, and the fixtures of the contract
├── CONTRACT              # Commit of the contract
├── LICENSE
├── Makefile
└── CMakeLists.txt
```

## Building & Verification

```sh
make pre-push
```

`make pre-push` runs every check:

1. `fmt-check`: `clang-format --dry-run --Werror`
2. `lint`: `clang-tidy` on the library, the tests and the examples
3. `test`: the tests in Release, with every fixture of the contract
4. `sanitize`: the same tests with the address and undefined behaviour sanitizers

It also needs Ninja, clang-format and clang-tidy. `LLVM_BIN` says where the last two are.

## Other Languages

- [flow-py](https://github.com/quantstratum/flow-py): Python
- [flow-js](https://github.com/quantstratum/flow-js): TypeScript
- [flow-go](https://github.com/quantstratum/flow-go): Go
- [flow-rs](https://github.com/quantstratum/flow-rs): Rust

## License

MIT; see [LICENSE](./LICENSE). It covers this client. The Flow service is proprietary software of QuantStratum.

## Contact Information

- **Author:** Joaquín Béjar García
- **Email:** joaquin.bejar@quantstratum.com
- **Telegram:** `@joaquin_bejar`
- **Repository:** <https://github.com/quantstratum/flow-cpp>
- **Service:** <https://flow.quantstratum.com>
- **Web:** <https://quantstratum.com>
