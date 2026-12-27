#include "fake.hpp"

#include <arpa/inet.h>
#include <array>
#include <atomic>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

/// The real transport against a server of this process.
namespace {

using flow::FlowClient;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

/// Answers each connection with the same bytes and closes it. Without bytes it never answers.
class Server {
public:
  explicit Server(std::string reply) : reply_(std::move(reply)) {
    listener_ = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof(address);
    auto* raw = reinterpret_cast<sockaddr*>(&address);
    check::that(::bind(listener_, raw, size) == 0 && ::listen(listener_, 8) == 0 &&
                    ::getsockname(listener_, raw, &size) == 0,
                "no loopback server");
    port_ = ntohs(address.sin_port);
    thread_ = std::jthread([this](const std::stop_token& stop) { serve(stop); });
  }
  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;
  Server(Server&&) = delete;
  Server& operator=(Server&&) = delete;
  ~Server() {
    thread_.request_stop();
    thread_.join();
    ::close(listener_);
  }

  [[nodiscard]] std::string url() const {
    return "http://127.0.0.1:" + std::to_string(port_);
  }
  [[nodiscard]] std::vector<std::string> requests() {
    const std::scoped_lock lock(mutex_);
    return requests_;
  }

private:
  void serve(const std::stop_token& stop) {
    std::vector<int> open;
    pollfd ready{.fd = listener_, .events = POLLIN, .revents = 0};
    while (!stop.stop_requested()) {
      if (::poll(&ready, 1, 10) <= 0) {
        continue;
      }
      const int peer = ::accept(listener_, nullptr, nullptr);
      check::that(peer >= 0, "accept");
      std::string request;
      std::array<char, 1024> buffer{};
      while (!request.contains("\r\n\r\n")) {
        const auto count = ::recv(peer, buffer.data(), buffer.size(), 0);
        if (count <= 0) {
          break;
        }
        request.append(buffer.data(), static_cast<std::size_t>(count));
      }
      {
        const std::scoped_lock lock(mutex_);
        requests_.push_back(request);
      }
      if (reply_.empty()) {
        open.push_back(peer);
        continue;
      }
      static_cast<void>(::send(peer, reply_.data(), reply_.size(), 0));
      ::close(peer);
    }
    for (const int peer : open) {
      ::close(peer);
    }
  }

  std::string reply_;
  int listener_ = -1;
  std::uint16_t port_ = 0;
  std::mutex mutex_;
  std::vector<std::string> requests_;
  std::jthread thread_;
};

std::string reply(const std::string& status, const std::string& headers, const std::string& body) {
  return "HTTP/1.1 " + status + "\r\n" + headers +
         "Content-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
}

FlowClient client(const std::string& url, milliseconds deadline = milliseconds(5000)) {
  auto options = fast(nullptr);
  options.base_url = url + "/api/v1";
  options.deadline = deadline;
  return check::ok(FlowClient::create(secret, options));
}

TEST(curl_sends_one_get_with_the_key_and_reads_the_answer) {
  Server server(reply("200 OK", "X-Quota-Limit: 10\r\n", quiet_page));
  const auto flow = client(server.url());
  for (int i = 0; i < 2; ++i) {
    const auto page = check::ok(flow.trades("xyz:NVDA").page());
    check::equal(page.limits.quota_limit.value_or(0), 10);
  }
  const auto requests = server.requests();
  check::equal(requests.size(), 2U);
  check::that(requests[0].starts_with("GET /api/v1/history/trades?market=xyz%3ANVDA HTTP/1.1\r\n"),
              requests[0]);
  check::contains(requests[0], "\r\nAuthorization: Bearer " + secret + "\r\n");
  check::contains(requests[0], "\r\nAccept-Encoding: gzip\r\n");
}

TEST(curl_does_not_follow_a_redirect) {
  Server other(reply("200 OK", "", quiet_page));
  Server server(reply("302 Found", "Location: " + other.url() + "/\r\n", ""));
  const auto error = check::error<flow::ApiError>(client(server.url()).trades("ETH").page());
  check::equal(error.status, 302);
  check::equal(server.requests().size(), 1U);
  check::equal(other.requests().size(), 0U);
}

TEST(curl_counts_the_body_after_decompression) {
  using namespace std::string_literals;
  // 2,000 spaces with gzip.
  const auto packed =
      "\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\xff\x53\x50\x18\x05\xa3\x60\x14\x8c\x82\x51\x30\x0a\x46\xc1\x50\x07\x00\x2a\xca\x16\x55\xd0\x07\x00\x00"s;
  check::that(packed.size() < 1000, "it is small before decompression");
  Server server(reply("200 OK", "Content-Encoding: gzip\r\n", packed));
  const auto error = check::error<flow::ProtocolError>(client(server.url()).trades("ETH").page());
  check::contains(error.message, "1000 bytes");
  check::equal(server.requests().size(), 1U);

  auto options = fast(nullptr);
  options.base_url = server.url();
  options.max_body_bytes = 2000;
  options.retry.attempts = 1;
  const auto flow = check::ok(FlowClient::create(secret, options));
  check::contains(check::error<flow::ProtocolError>(flow.trades("ETH").page()).message, "JSON");
}

TEST(curl_refuses_a_broken_encoding_and_tries_a_cut_body_again) {
  Server broken(reply("200 OK", "Content-Encoding: gzip\r\n", "not gzip"));
  const auto error = check::error<flow::ProtocolError>(client(broken.url()).trades("ETH").page());
  check::contains(error.message, "encoding");
  check::equal(broken.requests().size(), 1U);
  Server cut("HTTP/1.1 200 OK\r\nContent-Length: 1000\r\nConnection: close\r\n\r\n{");
  check::error<flow::TransportError>(client(cut.url()).trades("ETH").page());
  check::equal(cut.requests().size(), 3U);
}

TEST(curl_reports_a_refused_connection_without_the_key) {
  std::string url;
  {
    const Server gone("x");
    url = gone.url();
  }
  const auto result = client(url).trades("ETH").page();
  check::error<flow::TransportError>(result);
  check::that(!to_string(result.error()).contains(secret), "the error shows the key");
}

TEST(curl_stops_at_the_deadline) {
  Server server("");
  const auto start = steady_clock::now();
  const auto flow = client(server.url(), milliseconds(100));
  check::error<flow::DeadlineExceeded>(flow.trades("ETH").page());
  const auto spent = steady_clock::now() - start;
  check::that(spent >= milliseconds(100) && spent < milliseconds(3000), "the time of the deadline");
  check::equal(server.requests().size(), 1U);
}

TEST(curl_stops_when_it_is_cancelled) {
  Server server("");
  const auto flow = client(server.url());
  std::stop_source stop;
  steady_clock::time_point asked;
  const std::jthread later([&] {
    while (server.requests().empty()) {
      std::this_thread::sleep_for(milliseconds(5));
    }
    asked = steady_clock::now();
    stop.request_stop();
  });
  check::error<flow::Cancelled>(flow.trades("ETH").page(stop.get_token()));
  // Without the wake up it would take up to a second.
  check::that(steady_clock::now() - asked < milliseconds(500), "it was slow to stop");
}

TEST(one_client_serves_several_threads) {
  const Server server(reply("200 OK", "", quiet_page));
  const auto flow = client(server.url());
  std::atomic<int> correct = 0;
  {
    std::vector<std::jthread> threads;
    threads.reserve(4);
    for (int i = 0; i < 4; ++i) {
      threads.emplace_back([&] { correct += flow.trades("ETH").page().has_value() ? 1 : 0; });
    }
  }
  check::equal(correct.load(), 4);
}

} // namespace
