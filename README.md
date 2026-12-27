# flow-cpp

Read only C++23 client for the QuantStratum Flow data API, version 1.

**Draft.** The service is not open and no key exists yet. This client follows the REST contract of Flow at
the commit in `CONTRACT` and passes its 41 REST examples, copied to `tests/fixtures`. The stream comes later.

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

* Operations: `markets`, `coverage`, `trades`, `books`, `contexts`, `candles`, `funding`, `events`, `event`.
* Prices, sizes and rates are `flow::Decimal`, never a double. It keeps its digits and compares by value. Times are
  UTC milliseconds and windows are `[from_ms, to_ms)`.
* No rows and `coverage.complete` is a quiet market. No rows and a gap means that Flow does not know.
* A measure without a value has its reason in `unavailable`. A zero was observed.
* After `cursor_expired` the client does not start again alone: see "Pages" in the README of the contract.
* A call gives `std::expected`. `flow::Error` is one of `ApiError` (with `code`, `retryable`, `retry_after_ms` and
  `details`), `ProtocolError` (an answer that breaks the contract), `TransportError`, `DeadlineExceeded`,
  `Cancelled` and `InvalidArgument` (nothing was sent).
* Reads that can be tried again are tried up to four times within `ClientOptions::deadline`. Calls block; give a
  `std::stop_token` to stop one from another thread, also while it waits.
* The key is only for servers. It travels in a header, and the client does not follow redirects.

There are no orders, wallets, signing or paper trading. Publication and licence are not decided, so there are no
install or package rules.

## Build

It needs CMake 3.25, Ninja, a compiler with C++23 and libcurl 7.87 or later. CMake takes nlohmann/json 3.11 from the
machine, or else downloads the release that `CMakeLists.txt` pins. From another project, use
`add_subdirectory` and link `flow::flow`.

Run `make pre-push` for every check. It also needs clang-format and clang-tidy; `LLVM_BIN` says where they are.
