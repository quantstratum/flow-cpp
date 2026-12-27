#pragma once

#include "loopback.hpp"

#include <bit>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

/// The key of the answer that accepts a WebSocket: the SHA-1 of the key of the client and a fixed
/// text, in base 64.
inline std::string accept_key(const std::string& client_key) {
  auto text = client_key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
  const auto bits = text.size() * 8;
  text += '\x80';
  while (text.size() % 64 != 56) {
    text += '\0';
  }
  for (int shift = 56; shift >= 0; shift -= 8) {
    text += static_cast<char>((bits >> static_cast<unsigned>(shift)) & 0xFFU);
  }
  std::array<std::uint32_t, 5> h{0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
  for (std::size_t block = 0; block < text.size(); block += 64) {
    std::array<std::uint32_t, 80> words{};
    for (std::size_t i = 0; i < 64; ++i) {
      words.at(i / 4) = (words.at(i / 4) << 8U) | static_cast<unsigned char>(text[block + i]);
    }
    for (std::size_t i = 16; i < 80; ++i) {
      words.at(i) =
          std::rotl(words.at(i - 3) ^ words.at(i - 8) ^ words.at(i - 14) ^ words.at(i - 16), 1);
    }
    auto [a, b, c, d, e] = h;
    for (std::size_t i = 0; i < 80; ++i) {
      const auto [f, k] = i < 20   ? std::pair((b & c) | (~b & d), 0x5A827999U)
                          : i < 40 ? std::pair(b ^ c ^ d, 0x6ED9EBA1U)
                          : i < 60 ? std::pair((b & c) | (b & d) | (c & d), 0x8F1BBCDCU)
                                   : std::pair(b ^ c ^ d, 0xCA62C1D6U);
      const auto next = std::rotl(a, 5) + f + e + k + words.at(i);
      e = d;
      d = c;
      c = std::rotl(b, 30);
      b = a;
      a = next;
    }
    h = {h[0] + a, h[1] + b, h[2] + c, h[3] + d, h[4] + e};
  }
  constexpr std::string_view letters =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string result;
  for (std::size_t bit = 0; bit < 160; bit += 6) {
    std::uint32_t six = 0;
    for (std::size_t i = bit; i < bit + 6; ++i) {
      const auto one = i < 160 ? (h.at(i / 32) >> (31 - (i % 32))) & 1U : 0U;
      six = (six << 1U) | one;
    }
    result += letters[six];
  }
  return result + '=';
}

/// One accepted WebSocket.
class Socket {
public:
  Socket(const Peer& peer, const std::stop_token& stop) : peer_(&peer), stop_(&stop) {}

  void frame(unsigned first, const std::string& payload) const {
    peer_->send(bytes_of(first, payload));
  }
  /// Frames in only one write.
  void frames(const std::vector<std::pair<unsigned, std::string>>& all) const {
    std::string bytes;
    for (const auto& [first, payload] : all) {
      bytes += bytes_of(first, payload);
    }
    peer_->send(bytes);
  }
  void text(const std::string& payload) const {
    frame(0x81, payload);
  }
  void close(int code) const {
    frame(0x88, code_of(code));
  }
  static std::string code_of(int code) {
    return {static_cast<char>(code / 256), static_cast<char>(code % 256)};
  }
  static std::string bytes_of(unsigned first, const std::string& payload) {
    std::string bytes(1, static_cast<char>(first));
    if (payload.size() < 126) {
      bytes += static_cast<char>(payload.size());
    } else {
      bytes += static_cast<char>(126);
      bytes += static_cast<char>(payload.size() / 256);
      bytes += static_cast<char>(payload.size() % 256);
    }
    return bytes + payload;
  }

  /// The next frame of the client as its first byte and its text. None when it closed.
  std::optional<std::pair<unsigned, std::string>> read() {
    const auto need = [this](std::size_t size) {
      while (bytes_.size() < size) {
        const auto more = peer_->receive(*stop_);
        if (!more) {
          return false;
        }
        bytes_ += *more;
      }
      return true;
    };
    if (!need(2)) {
      return std::nullopt;
    }
    const auto byte = [this](std::size_t i) { return static_cast<unsigned char>(bytes_.at(i)); };
    check::that(byte(1) >= 128, "a frame of the client has a mask");
    std::size_t size = byte(1) - 128U;
    std::size_t start = 2;
    if (size == 126) {
      check::that(need(4), "half a frame");
      size = (byte(2) * 256U) + byte(3);
      start = 4;
    }
    check::that(size != 127 && need(start + 4 + size), "half a frame");
    std::string text;
    for (std::size_t i = 0; i < size; ++i) {
      text += static_cast<char>(byte(start + 4 + i) ^ byte(start + (i % 4)));
    }
    const unsigned first = byte(0);
    bytes_.erase(0, start + 4 + size);
    return std::pair(first, text);
  }

  /// The next text of the client. Empty when it closed.
  std::string read_text() {
    const auto got = read();
    return got && got->first == 0x81 ? got->second : "";
  }

  /// Until the client closes the connection.
  void wait_for_close() {
    while (read()) {
    }
  }

private:
  const Peer* peer_;
  const std::stop_token* stop_;
  std::string bytes_;
};

/// Runs one step for each connection, in order, and refuses the ones after the last.
class WsServer {
public:
  /// Either an answer of HTTP that refuses the opening, or what to do with the open socket.
  struct Step {
    std::string refusal{};
    std::function<void(Socket&)> play{};
  };

  explicit WsServer(std::vector<Step> steps) : steps_(std::move(steps)) {
    thread_ = std::jthread([this](const std::stop_token& stop) {
      try {
        serve(stop);
      } catch (const std::exception& error) {
        const std::scoped_lock lock(mutex_);
        failure_ = error.what();
      }
    });
  }

  [[nodiscard]] std::string url() const {
    return listener_.url();
  }
  [[nodiscard]] std::vector<std::string> requests() {
    const std::scoped_lock lock(mutex_);
    return requests_;
  }
  /// Fails when a check failed in a step.
  void verify() {
    const std::scoped_lock lock(mutex_);
    check::that(failure_.empty(), failure_);
  }

private:
  void serve(const std::stop_token& stop) {
    for (std::size_t i = 0; auto peer = listener_.accept(stop); ++i) {
      const auto head = peer->head(stop);
      {
        const std::scoped_lock lock(mutex_);
        requests_.push_back(head);
      }
      if (i >= steps_.size() || !steps_[i].play) {
        peer->send(i < steps_.size() ? steps_[i].refusal
                                     : reply("401 Unauthorized", "", "the test is over"));
        continue;
      }
      const std::string name = "Sec-WebSocket-Key: ";
      const auto start = head.find(name) + name.size();
      peer->send("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                 "Sec-WebSocket-Accept: " +
                 accept_key(head.substr(start, head.find("\r\n", start) - start)) + "\r\n\r\n");
      Socket socket(*peer, stop);
      steps_[i].play(socket);
    }
  }

  std::vector<Step> steps_;
  Listener listener_;
  std::mutex mutex_;
  std::vector<std::string> requests_;
  std::string failure_;
  std::jthread thread_;
};
