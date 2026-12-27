#include "fake.hpp"
#include "loopback.hpp"

#include <atomic>
#include <mutex>
#include <thread>

/// The real transport against a server of this process.
namespace {

using flow::FlowClient;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

/// Answers each connection with the same bytes and closes it. Without bytes it never answers.
class Server {
public:
  explicit Server(std::string answer) : answer_(std::move(answer)) {
    thread_ = std::jthread([this](const std::stop_token& stop) { serve(stop); });
  }

  [[nodiscard]] std::string url() const {
    return listener_.url();
  }
  [[nodiscard]] std::vector<std::string> requests() {
    const std::scoped_lock lock(mutex_);
    return requests_;
  }

private:
  void serve(const std::stop_token& stop) {
    std::vector<Peer> open;
    while (auto peer = listener_.accept(stop)) {
      auto request = peer->head(stop);
      {
        const std::scoped_lock lock(mutex_);
        requests_.push_back(std::move(request));
      }
      if (answer_.empty()) {
        open.push_back(*std::move(peer));
      } else {
        peer->send(answer_);
      }
    }
  }

  std::string answer_;
  Listener listener_;
  std::mutex mutex_;
  std::vector<std::string> requests_;
  std::jthread thread_;
};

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
