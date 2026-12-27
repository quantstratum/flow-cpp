// The last hour of BTC trades, and the parts of it that Flow does not know.
#include <chrono>
#include <cstdlib>
#include <flow/flow.hpp>
#include <format>
#include <iostream>
#include <variant>

namespace {

int fail(const flow::Error& error) {
  std::cerr << to_string(error) << '\n';
  if (const auto* api = std::get_if<flow::ApiError>(&error); api && api->retry_after_ms) {
    std::cerr << "wait " << *api->retry_after_ms << " ms before another try\n";
  }
  return 1;
}

} // namespace

int main() {
  const char* key = std::getenv("FLOW_API_KEY");
  if (key == nullptr) {
    std::cerr << "FLOW_API_KEY is not set\n";
    return 1;
  }
  const auto client = flow::FlowClient::create(key);
  if (!client) {
    return fail(client.error());
  }
  const auto from = flow::to_ms(std::chrono::system_clock::now() - std::chrono::hours(1));
  std::size_t count = 0;
  flow::Coverage coverage; // Each page has the one of the whole window.
  // After a 429 the client waits its retry_after_ms and asks again, four times in all.
  for (const auto& page : client->trades("BTC", {.from_ms = from}).pages()) {
    if (!page) {
      return fail(page.error());
    }
    coverage = page->coverage;
    count += page->rows.size();
    for (const auto& trade : page->rows) {
      std::cout << std::format("{:%F %T} {} {} {}\n", flow::from_ms(trade.received_ms), trade.side,
                               trade.price.to_string(), trade.size.to_string());
    }
  }
  for (const auto& gap : coverage.gaps) {
    std::cout << std::format("MISSING DATA from {:%F %T} to {:%F %T} {}\n",
                             flow::from_ms(gap.from_ms), flow::from_ms(gap.to_ms), gap.reason);
  }
  std::cout << count << " trades. Complete: " << (coverage.complete ? "yes" : "no") << '\n';
}
