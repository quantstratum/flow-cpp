#pragma once

#include "flow/error.hpp"
#include "flow/models.hpp"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace flow {

enum class Channel : std::uint8_t { trades, book };

[[nodiscard]] std::string_view to_string(Channel channel);

/// One stream to follow. A market key keeps its case.
struct Subscription {
  Channel channel = Channel::trades;
  std::string market;
};

/// The last prints. It replaces all that the caller had of this stream, and can be empty.
struct TradesSnapshot {
  std::string market;
  std::string epoch;
  std::int64_t sequence = 0;
  std::int64_t generated_ms = 0;
  std::vector<Trade> trades;
};

/// New prints, after the ones that came before.
struct TradesUpdate {
  std::string market;
  std::string epoch;
  std::int64_t sequence = 0;
  std::int64_t generated_ms = 0;
  std::vector<Trade> trades;
};

/// The whole present book, or none when there is no present book.
struct BookSnapshot {
  std::string market;
  std::string epoch;
  std::int64_t sequence = 0;
  std::int64_t generated_ms = 0;
  std::optional<Book> book;
};

/// The whole book after a change. The server can skip the ones in between.
struct BookUpdate {
  std::string market;
  std::string epoch;
  std::int64_t sequence = 0;
  std::int64_t generated_ms = 0;
  std::optional<Book> book;
};

/// Flow lost the venue since `from_ms`, and what came is not known. `to_ms` is none while it lasts;
/// another one with the same `from_ms` has the end. A book before it is not the present one.
struct StreamGap {
  Channel channel = Channel::trades;
  std::string market;
  std::int64_t from_ms = 0;
  std::optional<std::int64_t> to_ms;
  std::string reason;
};

/// The connection is lost and the next read tries again after `retry_in_ms`. Data can be old until
/// each stream gives a Resumed or a snapshot.
struct Disconnected {
  Error error;
  std::int64_t retry_in_ms = 0;
};

/// After a Disconnected, this stream goes on without a loss.
struct Resumed {
  Channel channel = Channel::trades;
  std::string market;
};

/// The server refused this subscription and will not take it later. The others go on.
struct Refused {
  Channel channel = Channel::trades;
  std::string market;
  ApiError error;
};

using StreamMessage = std::variant<TradesSnapshot, TradesUpdate, BookSnapshot, BookUpdate,
                                   StreamGap, Disconnected, Resumed, Refused>;

namespace detail {
class StreamReader;
} // namespace detail

/// The messages of one connection, which opens with the first read. Only one thread reads at a
/// time.
///
/// It reads nothing between two calls: when the caller is slow for long, the server closes the
/// connection, and the stream resumes. An error is the last element. Without one, the end says that
/// the server refused every subscription. To destroy it closes the connection.
class Stream {
public:
  explicit Stream(std::unique_ptr<detail::StreamReader> reader);
  Stream(Stream&& other) noexcept;
  Stream& operator=(Stream&& other) noexcept;
  Stream(const Stream&) = delete;
  Stream& operator=(const Stream&) = delete;
  ~Stream();

  /// Waits for the next message. None is the end.
  [[nodiscard]] std::optional<Result<StreamMessage>> next();

  class iterator {
  public:
    using value_type = Result<StreamMessage>;
    using difference_type = std::ptrdiff_t;

    explicit iterator(Stream* stream) : stream_(stream) {}
    value_type& operator*() const {
      return *stream_->current_; // NOLINT(bugprone-unchecked-optional-access)
    }
    value_type* operator->() const {
      return &*stream_->current_; // NOLINT(bugprone-unchecked-optional-access)
    }
    iterator& operator++() {
      stream_->current_ = stream_->next();
      return *this;
    }
    void operator++(int) {
      ++*this;
    }
    friend bool operator==(const iterator& it, std::default_sentinel_t /*end*/) {
      return !it.stream_->current_.has_value();
    }

  private:
    Stream* stream_;
  };

  /// Reads the first message of the loop.
  [[nodiscard]] iterator begin() {
    current_ = next();
    return iterator(this);
  }
  [[nodiscard]] std::default_sentinel_t end() const {
    return {};
  }

private:
  std::unique_ptr<detail::StreamReader> reader_;
  std::optional<Result<StreamMessage>> current_;
};

} // namespace flow
