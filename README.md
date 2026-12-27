# flow-cpp

Read only C++23 client for the QuantStratum Flow data API, version 1.

**Draft.** The service is not open and no key exists yet. This client follows the contract of Flow at the
commit in `CONTRACT` and passes its examples of REST and of the stream, copied to `tests/fixtures`.

```cpp
#include <flow/flow.hpp>

#include <cstdlib>
#include <iostream>

int main() {
  const char* key = std::getenv("FLOW_API_KEY");
  const auto flow = flow::FlowClient::create(key == nullptr ? "" : key);
  if (!flow) {
    std::cerr << to_string(flow.error()) << '\n';
    return 1;
  }
  const auto first = flow->trades("ETH", {.limit = 100}).page(); // one page
  for (const auto& page : flow->trades("ETH").pages()) {         // every page
    if (!page) {
      std::cerr << to_string(page.error()) << '\n'; // an error is the last element
      return 1;
    }
    for (const auto& trade : page->rows) {
      std::cout << trade.received_ms << ' ' << trade.price.to_string() << '\n';
    }
    if (!page->coverage.complete) {
      std::cout << "not known: " << page->coverage.gaps.size() << " gaps\n";
    }
  }
}
```

Two complete programs are in `examples`: `history.cpp` reads the last hour and `live.cpp` follows a market. They
take the key from `FLOW_API_KEY`.

* Operations: `markets`, `coverage`, `trades`, `books`, `contexts`, `candles`, `funding`, `events`, `event`.
* Prices, sizes and rates are `flow::Decimal`, never a double. It keeps its digits and compares by value. Times are
  UTC milliseconds and windows are `[from_ms, to_ms)`.
* No rows and `coverage.complete` is a quiet market. No rows and a gap means that Flow does not know.
* A measure without a value has its reason in `unavailable`. A zero was observed.
* After `cursor_expired` the client does not start again alone: see "Pages" in the README of the contract.
* A call gives `std::expected`. `flow::Error` is one of `ApiError` (with `code`, `retryable`, `retry_after_ms` and
  `details`), `ProtocolError` (an answer that breaks the contract), `TransportError`, `DeadlineExceeded`,
  `Cancelled`, `InvalidArgument` (nothing was sent) and `StreamClosed` (with the `code` of the close).
* Reads that can be tried again are tried up to four times within `ClientOptions::deadline`. Calls block; give a
  `std::stop_token` to stop one from another thread, also while it waits.
* The key is only for servers. It travels in a header, and the client does not follow redirects.

## Stream

```cpp
std::vector<flow::Trade> last;
for (const auto& message : flow->stream({{flow::Channel::trades, "ETH"}, {flow::Channel::book, "ETH"}})) {
  if (!message) {
    std::cerr << to_string(message.error()) << '\n'; // an error is the last element
  } else if (const auto* all = std::get_if<flow::TradesSnapshot>(&*message)) {
    last = all->trades; // replaces what you had, and can be empty
  } else if (const auto* more = std::get_if<flow::TradesUpdate>(&*message)) {
    last.insert(last.end(), more->trades.begin(), more->trades.end());
  } else if (const auto* lost = std::get_if<flow::Disconnected>(&*message)) {
    std::cout << "old data for now, next try in " << lost->retry_in_ms << " ms\n";
  } // and BookSnapshot, BookUpdate, StreamGap, Resumed, Refused
}
```

* The client keeps the order, asks for what it missed and connects again alone. After a `Disconnected`, each stream
  gives `Resumed` (nothing was lost) or a new snapshot (prints in between can be missing: ask `trades` later).
* A `book` in a message is the whole book, or none when there is no present one.
* `StreamGap` is a time that Flow did not see. While it lasts its `to_ms` is none; another one with the same
  `from_ms` ends it.
* `Refused` ends one stream and the others go on. When none is left, the loop ends.
* Read without long pauses. The service closes the connection of a slow reader, and then the client resumes.
* `next()` blocks. Give a `std::stop_token` to `stream` to stop it from another thread, or destroy the `Stream`.
* libcurl does not give the body of a refused opening. That `ApiError` has the status, `Retry-After` and the limits, but
  no `code`. A 429 with no quota left in the headers is final, and any other 429 is tried again.

There are no orders, wallets, signing or paper trading. Publication and licence are not decided, so there are no
install or package rules.

## Build

It needs CMake 3.25, Ninja, a compiler with C++23 and libcurl 8.14 or later with WebSocket built in. It was an
experiment until 8.11, and since 8.14 the client can send the pong itself. The SDK of macOS that we use has 8.14
and Ubuntu 26.04 has 8.18; Ubuntu 24.04 has 8.5, which is too old. CMake takes nlohmann/json 3.11 from the machine,
or else downloads the release that `CMakeLists.txt` pins. From another project, use `add_subdirectory` and link
`flow::flow`.

Run `make pre-push` for every check. It also needs clang-format and clang-tidy; `LLVM_BIN` says where they are.
