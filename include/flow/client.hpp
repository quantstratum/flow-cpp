#pragma once

#include "flow/error.hpp"
#include "flow/models.hpp"
#include "flow/stream.hpp"
#include "flow/transport.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace flow {

inline constexpr std::string_view default_base_url = "https://flow.quantstratum.com/api/v1";

/// Attempts in total and the bounds of the random wait between them.
struct RetryPolicy {
  int attempts = 4;
  std::chrono::milliseconds base{500};
  std::chrono::milliseconds cap{30'000};
};

struct ClientOptions {
  std::string base_url{default_base_url};
  /// Total time of a call, with its attempts and waits.
  std::chrono::milliseconds deadline{60'000};
  RetryPolicy retry{};
  /// Counted after decompression.
  std::size_t max_body_bytes = std::size_t{32} * 1024 * 1024;
  /// None uses libcurl.
  std::shared_ptr<Transport> transport{};
};

/// A window [from_ms, to_ms) in UTC milliseconds. Without an end the service uses its default.
struct WindowOptions {
  std::optional<std::int64_t> from_ms{};
  std::optional<std::int64_t> to_ms{};
};

struct ListOptions {
  std::optional<std::int64_t> from_ms{};
  std::optional<std::int64_t> to_ms{};
  std::optional<std::int64_t> limit{};
  std::optional<std::string> cursor{};
};

struct EventOptions {
  std::optional<std::string> market{};
  std::optional<std::string> kind{};
  std::optional<std::int64_t> from_ms{};
  std::optional<std::int64_t> to_ms{};
  std::optional<std::int64_t> limit{};
  std::optional<std::string> cursor{};
};

namespace detail {
class Http;
using Query = std::vector<std::pair<std::string, std::string>>;
} // namespace detail

template <class T> class Pages;

/// A list that is not read yet. A wrong argument is the error of its first read.
template <class T> class PagedRead {
public:
  /// One page.
  [[nodiscard]] Result<Page<T>> page(const std::stop_token& stop = {}) const {
    return read(std::nullopt, stop);
  }

  /// Every page from there to the end, for one range for. An error is the last element.
  [[nodiscard]] Pages<T> pages(std::stop_token stop = {}) const {
    return Pages<T>(*this, std::move(stop));
  }

private:
  friend class FlowClient;
  friend class Pages<T>;

  PagedRead(std::shared_ptr<const detail::Http> http, std::string path, std::string name,
            Result<detail::Query> query)
      : http_(std::move(http)), path_(std::move(path)), name_(std::move(name)),
        query_(std::move(query)) {}

  [[nodiscard]] Result<Page<T>> read(const std::optional<std::string>& cursor,
                                     const std::stop_token& stop) const;

  std::shared_ptr<const detail::Http> http_;
  std::string path_;
  std::string name_;
  Result<detail::Query> query_;
};

/// Reads a page each time that the loop advances. It can be gone through once.
template <class T> class Pages {
public:
  class iterator {
  public:
    using value_type = Result<Page<T>>;
    using difference_type = std::ptrdiff_t;

    explicit iterator(Pages* pages) : pages_(pages) {}
    value_type& operator*() const {
      return *pages_->current_; // NOLINT(bugprone-unchecked-optional-access)
    }
    value_type* operator->() const {
      return &*pages_->current_; // NOLINT(bugprone-unchecked-optional-access)
    }
    iterator& operator++() {
      pages_->advance();
      return *this;
    }
    void operator++(int) {
      ++*this;
    }
    friend bool operator==(const iterator& it, std::default_sentinel_t /*end*/) {
      return !it.pages_->current_.has_value();
    }

  private:
    Pages* pages_;
  };

  iterator begin() {
    if (!started_) {
      started_ = true;
      fetch(std::nullopt);
    }
    return iterator(this);
  }
  [[nodiscard]] std::default_sentinel_t end() const {
    return {};
  }

private:
  friend class PagedRead<T>;

  Pages(PagedRead<T> read, std::stop_token stop) : read_(std::move(read)), stop_(std::move(stop)) {
    if (read_.query_) {
      for (const auto& [name, value] : *read_.query_) {
        if (name == "cursor") {
          seen_.insert(value);
        }
      }
    }
  }

  void fetch(const std::optional<std::string>& cursor) {
    current_ = read_.read(cursor, stop_);
    // Kept apart, since the caller can move the page out.
    next_ = current_->has_value() ? (*current_)->next_cursor : std::nullopt;
  }

  void advance() {
    const auto cursor = std::exchange(next_, std::nullopt);
    if (!cursor) {
      current_.reset();
    } else if (!seen_.insert(*cursor).second) {
      current_ = std::unexpected(ProtocolError{.message = "the service repeated a cursor"});
    } else {
      fetch(cursor);
    }
  }

  PagedRead<T> read_;
  std::stop_token stop_;
  bool started_ = false;
  std::optional<Result<Page<T>>> current_;
  std::optional<std::string> next_;
  std::set<std::string> seen_;
};

/// Read only client. Its calls block, and several threads can use one client at once.
///
/// A market key keeps its case: ETH, xyz:NVDA, spot:HYPE-USDC. A stop token cancels a call during
/// a request and during a wait.
class FlowClient {
public:
  [[nodiscard]] static Result<FlowClient> create(ApiKey key, ClientOptions options = {});
  [[nodiscard]] static Result<FlowClient> create(std::string key, ClientOptions options = {});

  /// Every market of the catalog. With `delisted`, also the ones that the venue removed.
  [[nodiscard]] Result<MarketList> markets(bool delisted = false,
                                           const std::stop_token& stop = {}) const;

  /// What Flow recorded of one market: trades, book and contexts.
  [[nodiscard]] Result<CoverageReport> coverage(std::string_view market,
                                                const WindowOptions& options = {},
                                                const std::stop_token& stop = {}) const;

  /// Recorded prints, from the oldest to the newest by received_ms.
  [[nodiscard]] PagedRead<Trade> trades(std::string_view market,
                                        const ListOptions& options = {}) const;

  /// Recorded books of up to 20 levels a side, by received_ms.
  [[nodiscard]] PagedRead<Book> books(std::string_view market,
                                      const ListOptions& options = {}) const;

  /// Mark, oracle, open interest and funding as they were, by received_ms.
  [[nodiscard]] PagedRead<Context> contexts(std::string_view market,
                                            const ListOptions& options = {}) const;

  /// Candles of 1m, 5m, 15m, 1h, 4h or 1d, by open_ms. The service rounds both ends out to whole
  /// candles, and the page says the result.
  [[nodiscard]] PagedRead<Candle> candles(std::string_view market, std::string_view interval,
                                          const ListOptions& options = {}) const;

  /// Settled funding of a perpetual, by event_ms.
  [[nodiscard]] PagedRead<Funding> funding(std::string_view market,
                                           const ListOptions& options = {}) const;

  /// Market events, from the newest to the oldest by known_ms.
  [[nodiscard]] PagedRead<Event> events(const EventOptions& options = {}) const;

  /// One event at any age.
  [[nodiscard]] Result<EventAnswer> event(std::string_view event_id,
                                          const std::stop_token& stop = {}) const;

  /// The live trades and books of a fixed list of streams, over one connection of its own. For
  /// other streams open another one. A wrong list is the error of the first read.
  ///
  /// The first opening has the attempts and the deadline of a call. After it the stream connects
  /// again for as long as it is read. It always uses libcurl, also with another transport.
  [[nodiscard]] Stream stream(std::vector<Subscription> subscriptions,
                              std::stop_token stop = {}) const;

private:
  explicit FlowClient(std::shared_ptr<const detail::Http> http) : http_(std::move(http)) {}
  std::shared_ptr<const detail::Http> http_;
};

} // namespace flow
