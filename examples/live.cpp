// Live BTC trades, until Ctrl+C.
#include <cstdlib>
#include <flow/flow.hpp>
#include <iostream>
#include <string>
#include <variant>

namespace {

struct Print {
  void operator()(const flow::TradesSnapshot& m) const {
    std::cout << "start again from these " << m.trades.size() << " trades\n";
  }
  void operator()(const flow::TradesUpdate& m) const {
    for (const auto& trade : m.trades) {
      std::cout << trade.event_ms << ' ' << trade.side << ' ' << trade.price.to_string() << ' '
                << trade.size.to_string() << '\n';
    }
  }
  void operator()(const flow::StreamGap& m) const { // A second one with the same start has the end.
    std::cout << "MISSING DATA from " << m.from_ms << " to "
              << (m.to_ms ? std::to_string(*m.to_ms) : "now, and it still lasts") << '\n';
  }
  void operator()(const flow::Disconnected& m) const {
    std::cout << "NOT LIVE: " << to_string(m.error) << ". Next try in " << m.retry_in_ms << " ms\n";
  }
  void operator()(const flow::Resumed& /*m*/) const {
    std::cout << "live again, and nothing was lost\n";
  }
  void operator()(const flow::Refused& m) const {
    std::cout << "refused: " << to_string(m.error) << '\n';
  }
  void operator()(const flow::BookSnapshot& /*m*/) const {} // Only with Channel::book.
  void operator()(const flow::BookUpdate& /*m*/) const {}
};

} // namespace

int main() {
  const char* key = std::getenv("FLOW_API_KEY");
  if (key == nullptr) {
    std::cerr << "FLOW_API_KEY is not set\n";
    return 1;
  }
  const auto client = flow::FlowClient::create(key);
  if (!client) {
    std::cerr << to_string(client.error()) << '\n';
    return 1;
  }
  for (const auto& message :
       client->stream({{.channel = flow::Channel::trades, .market = "BTC"}})) {
    if (!message) {
      std::cerr << to_string(message.error()) << '\n';
      return 1;
    }
    std::visit(Print{}, *message);
    std::cout.flush();
  }
}
