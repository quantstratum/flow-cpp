#pragma once

#include "curl_common.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace flow::detail {

/// A whole message, or the close of the server with its code.
struct Frame {
  std::string text;
  std::optional<int> close;
};

/// One open connection.
class WebSocket {
public:
  using Clock = std::chrono::steady_clock;

  static Result<std::unique_ptr<WebSocket>> open(const HttpRequest& request,
                                                 const std::stop_token& stop);
  WebSocket(const WebSocket&) = delete;
  WebSocket& operator=(const WebSocket&) = delete;
  WebSocket(WebSocket&&) = delete;
  WebSocket& operator=(WebSocket&&) = delete;
  /// Says goodbye without waiting for the answer.
  ~WebSocket();

  Result<void> send(std::string_view text, Clock::time_point until, const std::stop_token& stop);

  /// None when nothing whole arrived in time.
  Result<std::optional<Frame>> receive(Clock::time_point until, const std::stop_token& stop);

  /// When something arrived for the last time, also a ping.
  [[nodiscard]] Clock::time_point last_arrival() const {
    return last_arrival_;
  }

private:
  explicit WebSocket(std::size_t max_bytes) : max_bytes_(max_bytes) {}

  Result<void> write(std::string_view text, unsigned type, Clock::time_point until,
                     const std::stop_token& stop);

  /// Waits for the socket. False when the time is over.
  Result<bool> wait(short events, Clock::time_point until, const std::stop_token& stop);

  Session session_;
  HeaderList headers_;
  Received received_;
  bool attached_ = false;
  curl_socket_t socket_ = CURL_SOCKET_BAD;
  std::size_t max_bytes_;
  std::string text_;
  std::string close_;
  std::string ping_;
  std::optional<std::string> pong_;
  /// After a failed pong the reading goes on without more of them.
  bool can_pong_ = true;
  Clock::time_point last_arrival_;
};

} // namespace flow::detail
