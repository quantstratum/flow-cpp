#include "fake.hpp"

#include <sstream>
#include <thread>

namespace {

using flow::ApiError;
using flow::ApiKey;
using flow::Cancelled;
using flow::FlowClient;
using flow::InvalidArgument;
using flow::ProtocolError;
using flow::TransportError;
using std::chrono::milliseconds;
using std::chrono::steady_clock;
using Answers = std::vector<flow::Result<flow::HttpResponse>>;

std::string error_body(const std::string& code, bool retryable, const std::string& delay,
                       const std::string& details = "{}") {
  return R"({"request_id":"r","error":{"code":")" + code + R"(","message":"m","retryable":)" +
         (retryable ? "true" : "false") + R"(,"retry_after_ms":)" + delay + R"(,"details":)" +
         details + "}}";
}

struct Outcome {
  flow::Result<flow::Page<flow::Trade>> result;
  std::size_t calls;
};

Outcome read(Answers answers) {
  const auto fake = std::make_shared<FakeTransport>(std::move(answers));
  const auto flow = check::ok(FlowClient::create(secret, fast(fake)));
  auto result = flow.trades("ETH").page();
  return {.result = std::move(result), .calls = fake->seen.size()};
}

TEST(the_key_goes_only_in_the_header) {
  const auto fake = std::make_shared<FakeTransport>(Answers{answer(200, quiet_page)});
  const auto flow = check::ok(FlowClient::create(secret, fast(fake)));
  check::ok(flow.trades("ETH").page());
  const auto& request = fake->seen.at(0);
  check::equal(request.key.header(), "Bearer " + secret);
  check::that(!request.url.contains(secret), "the key is in the address");
}

TEST(a_passing_failure_is_tried_again) {
  for (const int status : {429, 502, 503, 504}) {
    const auto outcome = read({answer(status), answer(200, quiet_page)});
    check::ok(outcome.result);
    check::equal(outcome.calls, 2U);
  }
}

TEST(any_other_status_is_an_error_at_once) {
  for (const int status : {204, 302, 400, 401, 403, 404, 410, 413, 500}) {
    const auto outcome = read(
        {answer(status, "why", {{"Location", "https://elsewhere.test/"}, {"x-request-id", "r1"}})});
    const auto error = check::error<ApiError>(outcome.result);
    check::equal(error.status, status);
    check::that(!error.retryable && !error.code, "it is final and has no code");
    check::equal(error.request_id.value_or(""), "r1");
    check::equal(outcome.calls, 1U);
  }
}

TEST(attempts_are_bounded_and_no_text_shows_the_key) {
  const auto down = std::unexpected(TransportError{"down"});
  const auto outcome = read({down, down, down});
  check::equal(to_string(outcome.result.error()), "down");
  check::equal(outcome.calls, 3U);
  std::ostringstream text;
  text << check::ok(ApiKey::create(secret));
  check::equal(text.str(), "ApiKey(redacted)");
}

TEST(a_wait_past_the_deadline_gives_the_reason_at_once) {
  for (const auto* wait : {"3600", "Fri, 31 Dec 2100 00:00:00 GMT"}) {
    const auto start = steady_clock::now();
    const auto outcome = read({answer(429, "", {{"Retry-After", wait}})});
    const auto error = check::error<ApiError>(outcome.result);
    check::that(error.retry_after_ms.value_or(0) >= 3'600'000, "the delay of the header");
    check::equal(outcome.calls, 1U);
    check::that(steady_clock::now() - start < milliseconds(1000), "it waited");
  }
}

TEST(a_wrong_retry_after_is_none) {
  for (const auto* wait : {"", "soon", "-5", "1.5", "99999999999999999999"}) {
    const auto outcome = read({answer(400, "", {{"Retry-After", wait}})});
    check::that(!check::error<ApiError>(outcome.result).retry_after_ms, wait);
  }
}

TEST(retry_after_is_respected) {
  const auto start = steady_clock::now();
  const auto outcome = read({answer(503, "", {{"Retry-After", "1"}}), answer(200, quiet_page)});
  check::ok(outcome.result);
  check::that(steady_clock::now() - start >= milliseconds(1000), "it did not wait");
}

TEST(the_delay_of_the_body_wins_over_the_header) {
  const auto outcome =
      read({answer(429, error_body("rate_limited", true, "1"), {{"Retry-After", "3600"}}),
            answer(200, quiet_page)});
  check::ok(outcome.result);
  check::equal(outcome.calls, 2U);
}

TEST(the_body_decides_that_an_error_is_final) {
  const auto outcome = read({answer(429, error_body("quota_exceeded", false, "null",
                                                    R"({"reset_ms":5,"scope":"a","more":[1]})"))});
  const auto error = check::error<ApiError>(outcome.result);
  check::equal(outcome.calls, 1U);
  check::equal(std::get<std::int64_t>(error.details.at("reset_ms")), 5);
  check::equal(std::get<std::string>(error.details.at("scope")), "a");
  check::equal(std::get<flow::JsonText>(error.details.at("more")).text, "[1]");
  check::equal(to_string(outcome.result.error()), "429 quota_exceeded: m");
}

TEST(an_error_of_another_shape_has_no_code) {
  const auto outcome = read({answer(500, error_body("internal", true, "1.5"))});
  const auto error = check::error<ApiError>(outcome.result);
  check::that(!error.code && !error.retryable, "a fraction is not a delay");
}

TEST(a_broken_answer_is_tried_again_and_a_large_one_is_not) {
  const auto broken = read({answer(200, "<html>"), answer(200, "<html>"), answer(200, "<html>")});
  check::that(check::error<ProtocolError>(broken.result).retryable, "a cut body");
  check::equal(broken.calls, 3U);
  const auto large = read({answer(200, std::string(1001, ' '))});
  check::contains(check::error<ProtocolError>(large.result).message, "1000 bytes");
  check::equal(large.calls, 1U);
}

TEST(an_absent_or_invalid_limit_is_none) {
  const auto outcome = read({answer(200, quiet_page,
                                    {{"x-ratelimit-limit", " 5 "},
                                     {"X-RateLimit-Remaining", "-1"},
                                     {"X-RateLimit-Reset", "1.5"},
                                     {"X-Quota-Limit", "99999999999999999"}})});
  const auto limits = check::ok(outcome.result).limits;
  check::equal(limits.rate_limit.value_or(0), 5);
  check::that(!limits.rate_remaining && !limits.rate_reset_s && !limits.quota_limit &&
                  !limits.quota_remaining && !limits.quota_reset_ms,
              "the others are none");
}

TEST(a_cancellation_stops_a_wait) {
  const auto fake =
      std::make_shared<FakeTransport>(Answers{answer(503, "", {{"Retry-After", "4"}})});
  const auto flow = check::ok(FlowClient::create(secret, fast(fake)));
  std::stop_source stop;
  const auto start = steady_clock::now();
  const std::jthread later([&stop] {
    std::this_thread::sleep_for(milliseconds(50));
    stop.request_stop();
  });
  check::error<Cancelled>(flow.trades("ETH").page(stop.get_token()));
  check::that(steady_clock::now() - start < milliseconds(2000), "it waited");
  check::equal(fake->seen.size(), 1U);
}

TEST(a_cancelled_token_sends_nothing) {
  const auto fake = std::make_shared<FakeTransport>(Answers{answer(200, quiet_page)});
  const auto flow = check::ok(FlowClient::create(secret, fast(fake)));
  // Only libstdc++ can request a stop from a const one.
  std::stop_source stop; // NOLINT(misc-const-correctness)
  stop.request_stop();
  check::error<Cancelled>(flow.markets(false, stop.get_token()));
  check::equal(fake->seen.size(), 0U);
}

TEST(an_unsafe_base_address_is_refused) {
  for (const auto* url :
       {"http://flow.test", "ftp://flow.test", "https://a:b@flow.test", "https://a@flow.test",
        "https://flow.test?k=1", "https://flow.test#a", "https://flow.test?", "flow.test", "",
        "http://127.0.0.1.flow.test", "http://localhost@flow.test", "https://flow.test/a b"}) {
    auto options = fast(nullptr);
    options.base_url = url;
    const auto error = check::error<InvalidArgument>(FlowClient::create(secret, options));
    check::contains(error.message, "base address");
  }
  for (const auto* url : {"https://flow.test/", "http://localhost:1", "http://127.0.0.1:1/api",
                          "http://[::1]:1", "HTTPS://flow.test"}) {
    auto options = fast(nullptr);
    options.base_url = url;
    check::ok(FlowClient::create(secret, options));
  }
}

TEST(wrong_options_are_refused) {
  auto options = fast(nullptr);
  options.deadline = milliseconds(0);
  check::error<InvalidArgument>(FlowClient::create(secret, options));
  options = fast(nullptr);
  options.max_body_bytes = 0;
  check::error<InvalidArgument>(FlowClient::create(secret, options));
  options = fast(nullptr);
  options.retry.attempts = 0;
  check::error<InvalidArgument>(FlowClient::create(secret, options));
}

TEST(a_broken_key_is_refused_without_showing_it) {
  for (const auto* key : {"", "secret\r\nX: y", "secret key", "secret\x7f", "secret\u00e9"}) {
    const auto error = check::error<InvalidArgument>(FlowClient::create(key));
    check::contains(error.message, "visible ASCII");
    check::that(!error.message.contains("secret"), "the message shows the key");
  }
}

} // namespace
