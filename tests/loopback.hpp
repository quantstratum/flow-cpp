#pragma once

#include "check.hpp"

#include <arpa/inet.h>
#include <array>
#include <cstdint>
#include <netinet/in.h>
#include <optional>
#include <poll.h>
#include <stop_token>
#include <string>
#include <sys/socket.h>
#include <unistd.h>

/// The end of a connection of the client, closed at the end.
class Peer {
public:
  explicit Peer(int socket) : socket_(socket) {}
  Peer(Peer&& other) noexcept : socket_(std::exchange(other.socket_, -1)) {}
  Peer(const Peer&) = delete;
  Peer& operator=(const Peer&) = delete;
  Peer& operator=(Peer&&) = delete;
  ~Peer() {
    if (socket_ >= 0) {
      ::close(socket_);
    }
  }

  void send(const std::string& bytes) const {
    static_cast<void>(::send(socket_, bytes.data(), bytes.size(), 0));
  }

  /// Some bytes. None when the client closed it or the test is over.
  [[nodiscard]] std::optional<std::string> receive(const std::stop_token& stop) const {
    pollfd ready{.fd = socket_, .events = POLLIN, .revents = 0};
    while (::poll(&ready, 1, 10) <= 0) {
      if (stop.stop_requested()) {
        return std::nullopt;
      }
    }
    std::array<char, 1024> buffer{};
    const auto count = ::recv(socket_, buffer.data(), buffer.size(), 0);
    return count > 0 ? std::optional(std::string(buffer.data(), static_cast<std::size_t>(count)))
                     : std::nullopt;
  }

  /// The head of an HTTP request.
  [[nodiscard]] std::string head(const std::stop_token& stop) const {
    std::string request;
    while (!request.contains("\r\n\r\n")) {
      const auto more = receive(stop);
      if (!more) {
        break;
      }
      request += *more;
    }
    return request;
  }

private:
  int socket_;
};

/// A free port of 127.0.0.1.
class Listener {
public:
  Listener() : socket_(::socket(AF_INET, SOCK_STREAM, 0)) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof(address);
    auto* raw = reinterpret_cast<sockaddr*>(&address);
    check::that(socket_ >= 0 && ::bind(socket_, raw, size) == 0 && ::listen(socket_, 8) == 0 &&
                    ::getsockname(socket_, raw, &size) == 0,
                "no loopback server");
    port_ = ntohs(address.sin_port);
  }
  Listener(const Listener&) = delete;
  Listener& operator=(const Listener&) = delete;
  Listener(Listener&&) = delete;
  Listener& operator=(Listener&&) = delete;
  ~Listener() {
    ::close(socket_);
  }

  [[nodiscard]] std::string url() const {
    return "http://127.0.0.1:" + std::to_string(port_);
  }

  /// None when the test is over.
  [[nodiscard]] std::optional<Peer> accept(const std::stop_token& stop) const {
    pollfd ready{.fd = socket_, .events = POLLIN, .revents = 0};
    while (!stop.stop_requested()) {
      if (::poll(&ready, 1, 10) > 0) {
        return Peer(::accept(socket_, nullptr, nullptr));
      }
    }
    return std::nullopt;
  }

private:
  int socket_;
  std::uint16_t port_ = 0;
};

inline std::string reply(const std::string& status, const std::string& headers,
                         const std::string& body) {
  return "HTTP/1.1 " + status + "\r\n" + headers +
         "Content-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
}
