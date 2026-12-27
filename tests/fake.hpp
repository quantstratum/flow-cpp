#pragma once

#include "check.hpp"

#include <chrono>
#include <flow/flow.hpp>
#include <map>
#include <memory>
#include <string>
#include <vector>

/// A transport with prepared answers, which keeps the requests.
class FakeTransport final : public flow::Transport {
public:
  explicit FakeTransport(std::vector<flow::Result<flow::HttpResponse>> answers, bool repeat = false)
      : answers_(std::move(answers)), repeat_(repeat) {}

  flow::Result<flow::HttpResponse> get(const flow::HttpRequest& request,
                                       const std::stop_token& /*stop*/) override {
    const auto index = seen.size();
    seen.push_back(request);
    times.push_back(std::chrono::steady_clock::now());
    if (index >= answers_.size() && !repeat_) {
      return std::unexpected(flow::InvalidArgument{"the test has no more answers"});
    }
    return answers_.at(std::min(index, answers_.size() - 1));
  }

  std::vector<flow::HttpRequest> seen;
  std::vector<std::chrono::steady_clock::time_point> times;

private:
  std::vector<flow::Result<flow::HttpResponse>> answers_;
  bool repeat_;
};

inline flow::HttpResponse answer(int status, std::string body = "",
                                 const std::map<std::string, std::string>& headers = {}) {
  flow::HttpResponse response{.status = status, .headers = {}, .body = std::move(body)};
  for (const auto& [name, value] : headers) {
    response.headers.add(name, value);
  }
  return response;
}

inline const std::string secret = "test-key-not-real";
inline const std::string quiet_page =
    R"({"meta":{"request_id":"r","generated_ms":5,"source":"recorded","calculation":null},)"
    R"("market":"ETH","window":{"from_ms":1,"to_ms":2},)"
    R"("coverage":{"dataset":"trades","complete":true,"through_ms":2,"gaps":[]},)"
    R"("trades":[],"page":{"next":null}})";

/// Three attempts without a wait between them.
inline flow::ClientOptions fast(std::shared_ptr<flow::Transport> transport) {
  using std::chrono::milliseconds;
  return {.base_url = "https://flow.test/api/v1",
          .deadline = milliseconds(5000),
          .retry = {.attempts = 3, .base = milliseconds(0), .cap = milliseconds(0)},
          .max_body_bytes = 1000,
          .transport = std::move(transport)};
}
