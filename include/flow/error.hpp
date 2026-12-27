#pragma once

#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <string>
#include <variant>

namespace flow {

/// What the headers say of the limits of the key. None when a header is absent or not a number.
struct Limits {
  std::optional<std::int64_t> rate_limit;
  std::optional<std::int64_t> rate_remaining;
  std::optional<std::int64_t> rate_reset_s;
  std::optional<std::int64_t> quota_limit;
  std::optional<std::int64_t> quota_remaining;
  std::optional<std::int64_t> quota_reset_ms;
};

/// JSON that is neither a text nor an integer from 0 to 2^53 - 1.
struct JsonText {
  std::string text;
};
using Detail = std::variant<std::string, std::int64_t, JsonText>;

/// The service refused the request or failed.
struct ApiError {
  /// 0 when it came inside an open stream.
  int status = 0;
  /// None when the body is not an error of Flow. An unknown code arrives as it came.
  std::optional<std::string> code;
  std::string message;
  bool retryable = false;
  std::optional<std::int64_t> retry_after_ms;
  std::map<std::string, Detail> details;
  std::optional<std::string> request_id;
  Limits limits;
};

/// A correct status with an answer that does not follow the contract. Never an empty list.
struct ProtocolError {
  std::string message;
  bool retryable = false;
};

/// The request got no complete answer.
struct TransportError {
  std::string message;
};

/// The total time of the call, retries included, ran out.
struct DeadlineExceeded {};

/// The stop token of the call was used.
struct Cancelled {};

/// A wrong argument. Nothing was sent.
struct InvalidArgument {
  std::string message;
};

/// The server closed a stream with this code of WebSocket.
struct StreamClosed {
  int code = 0;
  std::string reason;
};

using Error = std::variant<ApiError, ProtocolError, TransportError, DeadlineExceeded, Cancelled,
                           InvalidArgument, StreamClosed>;

template <class T> using Result = std::expected<T, Error>;

/// One line for a person or a log. It never holds the key.
[[nodiscard]] std::string to_string(const Error& error);

} // namespace flow
