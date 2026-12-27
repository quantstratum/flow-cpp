#include "websocket.hpp"

#include "http.hpp"

#include <algorithm>
#include <array>
#include <curl/websockets.h>
#include <format>

namespace flow::detail {
namespace {

/// The code of a close frame without one.
constexpr int no_code = 1005;

/// libcurl does not give the body of a refused opening, so only its status and headers count.
ApiError refused_opening(const HttpResponse& response) {
  auto error = api_error(response);
  error.message = "the opening of the stream was refused";
  if (response.status == 429 && error.limits.quota_remaining == 0) {
    error.message = "the key used its requests of the day";
    error.retryable = false;
    return error;
  }
  // In the contract a 500 is always the code internal, which can be tried again.
  error.retryable = error.retryable || response.status == 500;
  return error;
}

Frame close_frame(const std::string& payload) {
  if (payload.size() < 2) {
    return {.text = {}, .close = no_code};
  }
  const auto high = static_cast<unsigned char>(payload[0]);
  const auto low = static_cast<unsigned char>(payload[1]);
  return {.text = payload.substr(2), .close = (high * 256) + low};
}

} // namespace

Result<std::unique_ptr<WebSocket>> WebSocket::open(const HttpRequest& request,
                                                   const std::stop_token& stop) {
  const BlockSigpipe block;
  std::unique_ptr<WebSocket> socket(new WebSocket(request.max_body_bytes));
  auto* easy = socket->session_.easy.get();
  auto* multi = socket->session_.multi.get();
  socket->headers_ = request_headers(request.key);
  if (easy == nullptr || multi == nullptr || socket->headers_ == nullptr) {
    return failed(CURLE_OUT_OF_MEMORY);
  }
  auto code = set_common(easy, request, socket->headers_.get(), socket->received_);
  if (code == CURLE_OK) {
    code = curl_easy_setopt(easy, CURLOPT_CONNECT_ONLY, 2L);
  }
  if (code == CURLE_OK) {
    // The pong of libcurl would end the reading when it cannot be sent.
    code = curl_easy_setopt(easy, CURLOPT_WS_OPTIONS, static_cast<long>(CURLWS_NOAUTOPONG));
  }
  if (code == CURLE_OK) {
    code = curl_easy_setopt(easy, CURLOPT_HTTP_VERSION, static_cast<long>(CURL_HTTP_VERSION_1_1));
  }
  if (code != CURLE_OK) {
    return failed(code);
  }
  if (curl_multi_add_handle(multi, easy) != CURLM_OK) {
    return failed(CURLE_FAILED_INIT);
  }
  // It stays attached, since the multi handle owns the connection.
  socket->attached_ = true;
  const auto done = run(multi, request.deadline, stop);
  if (!done) {
    return std::unexpected(done.error());
  }
  long status = 0;
  curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &status);
  if (*done == CURLE_HTTP_RETURNED_ERROR && status != 0) {
    socket->received_.response.status = static_cast<int>(status);
    return std::unexpected(refused_opening(socket->received_.response));
  }
  if (*done != CURLE_OK) {
    return failed(*done);
  }
  if (curl_easy_getinfo(easy, CURLINFO_ACTIVESOCKET, &socket->socket_) != CURLE_OK ||
      socket->socket_ == CURL_SOCKET_BAD) {
    return failed(CURLE_COULDNT_CONNECT);
  }
  socket->last_arrival_ = Clock::now();
  return socket;
}

WebSocket::~WebSocket() {
  const BlockSigpipe block;
  if (socket_ != CURL_SOCKET_BAD) {
    constexpr std::array<char, 2> normal{'\x03', '\xe8'}; // 1000
    std::size_t sent = 0;
    curl_ws_send(session_.easy.get(), normal.data(), normal.size(), &sent, 0, CURLWS_CLOSE);
  }
  if (attached_) {
    curl_multi_remove_handle(session_.multi.get(), session_.easy.get());
  }
  session_.easy.reset();
  session_.multi.reset();
}

Result<bool> WebSocket::wait(short events, Clock::time_point until, const std::stop_token& stop) {
  auto* multi = session_.multi.get();
  const std::stop_callback wake(stop, [multi] { curl_multi_wakeup(multi); });
  while (!stop.stop_requested()) {
    // It looks once also when the time is over: a process that was stopped can have data to read.
    const auto left = std::max(std::chrono::ceil<std::chrono::milliseconds>(until - Clock::now()),
                               std::chrono::milliseconds(0));
    curl_waitfd ready{.fd = socket_, .events = events, .revents = 0};
    const auto time = static_cast<int>(std::min<std::int64_t>(left.count(), 1000));
    if (curl_multi_poll(multi, &ready, 1, time, nullptr) != CURLM_OK) {
      return failed(CURLE_RECV_ERROR);
    }
    if (ready.revents != 0) {
      return true;
    }
    if (left.count() == 0) {
      return false;
    }
  }
  return std::unexpected(Cancelled{});
}

Result<void> WebSocket::send(std::string_view text, Clock::time_point until,
                             const std::stop_token& stop) {
  return write(text, CURLWS_TEXT, until, stop);
}

Result<void> WebSocket::write(std::string_view text, unsigned type, Clock::time_point until,
                              const std::stop_token& stop) {
  const BlockSigpipe block;
  do {
    std::size_t sent = 0;
    const auto code = curl_ws_send(session_.easy.get(), text.data(), text.size(), &sent, 0, type);
    text.remove_prefix(std::min(sent, text.size()));
    if (code == CURLE_AGAIN) {
      const auto ready = wait(CURL_WAIT_POLLOUT, until, stop);
      if (!ready) {
        return std::unexpected(ready.error());
      }
      if (!*ready) {
        return failed(CURLE_OPERATION_TIMEDOUT);
      }
    } else if (code != CURLE_OK) {
      return failed(code);
    }
  } while (!text.empty());
  return {};
}

Result<std::optional<Frame>> WebSocket::receive(Clock::time_point until,
                                                const std::stop_token& stop) {
  const BlockSigpipe block;
  std::array<char, 16'384> buffer{};
  while (true) {
    std::size_t count = 0;
    const curl_ws_frame* meta = nullptr;
    const auto code =
        curl_ws_recv(session_.easy.get(), buffer.data(), buffer.size(), &count, &meta);
    if (code == CURLE_AGAIN) {
      // A pong to a closed connection brings a reset, which discards what is not read yet. So it
      // goes when nothing is left to read, and only the last ping needs one.
      if (const auto pong = std::exchange(pong_, std::nullopt); pong && can_pong_) {
        can_pong_ = write(*pong, CURLWS_PONG, until, stop).has_value();
        continue;
      }
      const auto ready = wait(CURL_WAIT_POLLIN, until, stop);
      if (!ready) {
        return std::unexpected(ready.error());
      }
      if (!*ready) {
        return std::nullopt;
      }
      last_arrival_ = Clock::now();
      continue;
    }
    if (code == CURLE_GOT_NOTHING) {
      return std::unexpected(TransportError{"the server closed the connection"});
    }
    if (code != CURLE_OK || meta == nullptr) {
      return failed(code == CURLE_OK ? CURLE_RECV_ERROR : code);
    }
    last_arrival_ = Clock::now();
    const auto flags = static_cast<unsigned>(meta->flags);
    const bool whole = meta->bytesleft == 0;
    if ((flags & CURLWS_CLOSE) != 0) {
      close_.append(buffer.data(), count);
      if (whole) {
        return close_frame(close_);
      }
      continue;
    }
    if ((flags & CURLWS_PONG) != 0) {
      continue;
    }
    if ((flags & CURLWS_PING) != 0) {
      ping_.append(buffer.data(), count);
      if (whole) {
        pong_ = std::exchange(ping_, {});
      }
      continue;
    }
    if (count > max_bytes_ - text_.size()) {
      return std::unexpected(
          ProtocolError{.message = std::format("a message exceeds {} bytes", max_bytes_)});
    }
    text_.append(buffer.data(), count);
    if (whole && (flags & CURLWS_CONT) == 0) {
      return Frame{.text = std::exchange(text_, {}), .close = std::nullopt};
    }
  }
}

} // namespace flow::detail
