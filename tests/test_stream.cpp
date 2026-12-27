#include "fake.hpp"
#include "stream_reader.hpp"
#include "ws_server.hpp"

#include <algorithm>
#include <csignal>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <thread>

/// The stream against a WebSocket server of this process.
namespace {

using flow::Channel;
using nlohmann::json;
using std::chrono::milliseconds;
using std::chrono::steady_clock;
using Messages = std::vector<std::string>;
using Step = WsServer::Step;

const std::vector<flow::Subscription> trades{{.channel = Channel::trades, .market = "ETH"}};
const std::vector<flow::Subscription> books{{.channel = Channel::book, .market = "ETH"}};

flow::ClientOptions options_for(const WsServer& server) {
  auto options = fast(nullptr);
  options.base_url = server.url() + "/api/v1";
  return options;
}

flow::Stream open(const flow::ClientOptions& options, std::vector<flow::Subscription> subscriptions,
                  std::stop_token stop = {}, milliseconds silence = milliseconds(5000)) {
  auto http =
      check::ok(flow::detail::Http::create(check::ok(flow::ApiKey::create(secret)), options));
  return flow::Stream(std::make_unique<flow::detail::StreamReader>(
      std::move(http), std::move(subscriptions), std::move(stop), silence));
}

std::string name(const auto& m) {
  return std::format("{}:{}", to_string(m.channel), m.market);
}

std::string rows(const std::vector<flow::Trade>& list) {
  std::string text;
  for (const auto& trade : list) {
    text += " " + trade.price.to_string();
  }
  return text;
}

struct Shown {
  std::string operator()(const flow::TradesSnapshot& m) const {
    return std::format("snapshot trades:{} {} {}{}", m.market, m.epoch, m.sequence, rows(m.trades));
  }
  std::string operator()(const flow::TradesUpdate& m) const {
    return std::format("update trades:{} {} {}{}", m.market, m.epoch, m.sequence, rows(m.trades));
  }
  std::string operator()(const flow::BookSnapshot& m) const {
    return std::format("snapshot book:{} {} {} {}", m.market, m.epoch, m.sequence,
                       m.book ? m.book->bids.at(0).price.to_string() : "none");
  }
  std::string operator()(const flow::BookUpdate& m) const {
    return std::format("update book:{} {} {} {}", m.market, m.epoch, m.sequence,
                       m.book ? m.book->bids.at(0).price.to_string() : "none");
  }
  std::string operator()(const flow::StreamGap& m) const {
    return std::format("gap {} {} {} {}", name(m), m.from_ms,
                       m.to_ms ? std::to_string(*m.to_ms) : "null", m.reason);
  }
  std::string operator()(const flow::Disconnected& m) const {
    return "disconnected: " + to_string(m.error);
  }
  std::string operator()(const flow::Resumed& m) const {
    return "resumed " + name(m);
  }
  std::string operator()(const flow::Refused& m) const {
    return std::format("refused {} {}", name(m), m.error.code.value_or("none"));
  }
};

/// Everything until the end, with its error as the last one.
Messages read_all(flow::Stream stream) {
  Messages result;
  for (const auto& message : stream) {
    result.push_back(message ? std::visit(Shown{}, *message)
                             : "error: " + to_string(message.error()));
    check::that(!result.back().contains(secret), "a text shows the key");
  }
  check::that(!stream.next().has_value(), "the end stays the end");
  return result;
}

void same(const Messages& found, const Messages& wanted,
          std::source_location at = std::source_location::current()) {
  std::string text;
  for (const auto& line : found) {
    text += "\n  " + line;
  }
  check::that(found == wanted, "other messages:" + text, at);
}

std::string snapshot(const std::string& stream, const std::string& epoch, int sequence,
                     const std::string& data = R"({"trades":[]})") {
  return std::format(R"({{"type":"snapshot","stream":"{}","epoch":"{}","sequence":{},)"
                     R"("generated_ms":5,"data":{}}})",
                     stream, epoch, sequence, data);
}

std::string update(const std::string& stream, const std::string& epoch, int sequence,
                   const std::string& data = R"({"trades":[]})") {
  auto text = snapshot(stream, epoch, sequence, data);
  const std::string type = "snapshot";
  return text.replace(text.find(type), type.size(), "update");
}

std::string stream_error(const std::string& id, const std::string& code, bool retryable,
                         const std::string& delay) {
  return std::format(R"({{"type":"error","id":{},"stream":null,"error":{{"code":"{}",)"
                     R"("message":"m","retryable":{},"retry_after_ms":{},"details":{{}}}}}})",
                     id, code, retryable, delay);
}

/// Reads one request of the client and compares it.
void expect(Socket& socket, const std::string& wanted) {
  const auto text = socket.read_text();
  check::that(!text.empty() && json::parse(text) == json::parse(wanted),
              "the client sent " + text + ", wanted " + wanted);
}

const std::string subscribe_trades =
    R"({"op":"subscribe","id":"1","channel":"trades","market":"ETH"})";
const std::string subscribe_book = R"({"op":"subscribe","id":"1","channel":"book","market":"ETH"})";
const std::string revoked = "error: the server closed the stream with 4401";

// The examples of the contract.

std::string shown_data(const json& frame) {
  std::string text;
  for (const auto& trade : frame.at("data").at("trades")) {
    text += " " + trade.at("price").get<std::string>();
  }
  return text;
}

/// What the caller must see for the action of each frame. A close with 4401 ends every example.
Messages wanted_messages(const json& frames) {
  Messages wanted;
  for (const auto& frame : frames) {
    if (!frame.contains("action")) {
      continue;
    }
    const std::string action = frame["action"];
    if (action == "stop") {
      break;
    }
    if (action == "reconnect_and_resume") {
      wanted.push_back(frame.contains("close")
                           ? std::format("disconnected: the server closed the stream with {}",
                                         frame["close"].get<int>())
                           : "disconnected: the answer is not valid JSON");
      wanted.emplace_back("resumed trades:ETH");
      continue;
    }
    if (action == "none" || action == "ignore" || action == "resume" || action == "wait_snapshot") {
      continue;
    }
    const auto text = json::parse(frame.at("text").get<std::string>());
    if (action == "replace" || action == "apply") {
      wanted.push_back(std::format(
          "{} trades:ETH {} {}{}", action == "replace" ? "snapshot" : "update",
          text["epoch"].get<std::string>(), frame["applied"].get<int>(), shown_data(text)));
    } else if (action == "mark_gap") {
      wanted.push_back(std::format("gap trades:ETH {} {} {}", text["from_ms"].dump(),
                                   text["to_ms"].dump(), text["reason"].get<std::string>()));
    } else if (action == "fail_request") {
      const auto market = json::parse(frames[0].at("text").get<std::string>()).at("market");
      wanted.push_back(std::format("refused trades:{} {}", market.get<std::string>(),
                                   text["error"]["code"].get<std::string>()));
      return wanted; // It was the only one, so the sequence ends without an error.
    } else {
      throw check::Failure("unknown action " + action);
    }
  }
  wanted.push_back(revoked);
  return wanted;
}

void run_example(const std::filesystem::path& path) {
  std::ifstream file(path);
  auto frames = json::parse(file).at("frames");
  std::string market;
  std::string epoch;
  std::optional<int> resume_after;
  for (auto& frame : frames) {
    if (frame.value("from", "") == "client") {
      auto text = json::parse(frame["text"].get<std::string>());
      if (text["id"] == "21") { // It stands for the request after 20 streams.
        text["id"] = "1";
      }
      if (market.empty()) {
        market = text.at("market");
      }
      frame["text"] = text.dump();
    } else if (frame.contains("text")) {
      auto text = frame["text"].get<std::string>();
      if (const auto id = text.find(R"("id":"21")"); id != std::string::npos) {
        text.replace(id, 9, R"("id":"1")");
        frame["text"] = text;
      }
      if (frame["action"] == "replace") {
        epoch = json::parse(text).at("epoch");
      }
    }
    if (frame.value("action", "") == "reconnect_and_resume") {
      resume_after = frame.value("applied", 40);
    }
  }
  std::vector<Step> steps{{.play = [&](Socket& socket) {
    for (const auto& frame : frames) {
      if (frame.contains("close")) {
        socket.close(frame["close"]);
      } else if (frame["from"] == "client") {
        expect(socket, frame["text"]);
      } else {
        socket.text(frame["text"]);
      }
    }
    if (!resume_after) {
      socket.close(4401);
    }
    socket.wait_for_close();
  }}};
  if (resume_after) {
    steps.push_back({.play = [&](Socket& socket) {
      expect(socket, json{{"op", "resume"},
                          {"id", "1"},
                          {"stream", "trades:" + market},
                          {"epoch", epoch},
                          {"after", *resume_after}}
                         .dump());
      socket.text(json{{"type", "resumed"},
                       {"id", "1"},
                       {"stream", "trades:" + market},
                       {"epoch", epoch},
                       {"after", *resume_after}}
                      .dump());
      socket.close(4401);
      socket.wait_for_close();
    }});
  }
  WsServer server(std::move(steps));
  auto options = options_for(server);
  options.max_body_bytes = 10'000;
  const auto found = read_all(open(options, {{.channel = Channel::trades, .market = market}}));
  server.verify();
  same(found, wanted_messages(frames));
}

const bool registered = [] {
  int count = 0;
  for (const auto& entry : std::filesystem::directory_iterator(FLOW_FIXTURES)) {
    const auto file = entry.path().filename().string();
    if (file.starts_with("stream-")) {
      ++count;
      check::add(file, [path = entry.path()] { run_example(path); });
    }
  }
  check::add("the_examples_of_the_stream_are_there", [count] { check::equal(count, 13); });
  return true;
}();

TEST(a_stream_opens_with_the_key_only_in_the_header) {
  WsServer server({{.play = [](Socket& socket) { socket.close(4401); }}});
  const auto options = options_for(server);
  const auto flow = check::ok(flow::FlowClient::create(secret, options));
  same(read_all(flow.stream(trades)), {revoked});
  const auto head = server.requests().at(0);
  check::that(head.starts_with("GET /api/v1/stream HTTP/1.1\r\n"), head);
  check::contains(head, "\r\nAuthorization: Bearer " + secret + "\r\n");
}

TEST(a_wrong_list_of_streams_opens_nothing) {
  WsServer server({});
  const auto flow = check::ok(flow::FlowClient::create(secret, options_for(server)));
  const auto refused = [&](std::vector<flow::Subscription> list, const std::string& part) {
    auto stream = flow.stream(std::move(list));
    check::contains(check::error<flow::InvalidArgument>(stream.next().value()).message, part);
    check::that(!stream.next(), "it is the end");
  };
  refused({}, "one subscription");
  refused({{.market = ""}}, "market");
  refused({{.market = std::string(65, 'a')}}, "market");
  refused({trades[0], books[0], trades[0]}, "trades:ETH");
  check::equal(server.requests().size(), 0U);
}

TEST(a_refused_opening_has_its_status) {
  const std::string body = R"({"request_id":"r","error":{"code":"unauthorized","message":"m",)"
                           R"("retryable":false,"retry_after_ms":null,"details":{}}})";
  for (const auto* status : {"401 Unauthorized", "403 Forbidden", "302 Found"}) {
    WsServer server({{.refusal = reply(status, "Location: /x\r\nX-Request-Id: r1\r\n", body)}});
    auto stream = open(options_for(server), trades);
    const auto error = check::error<flow::ApiError>(stream.next().value());
    check::equal(std::to_string(error.status), std::string(status).substr(0, 3));
    check::that(!error.retryable && !error.code, "libcurl does not give the body");
    check::equal(error.request_id.value_or(""), "r1");
    check::that(!stream.next(), "it is the end");
    check::equal(server.requests().size(), 1U);
  }
}

TEST(a_first_opening_is_tried_again_a_few_times) {
  const Step busy{.refusal = reply("503 Service Unavailable", "Retry-After: 0\r\n", "{}")};
  WsServer never({busy, busy, busy, busy});
  auto stream = open(options_for(never), trades);
  const auto error = check::error<flow::ApiError>(stream.next().value());
  check::equal(error.status, 503);
  check::equal(error.retry_after_ms.value_or(-1), 0);
  check::equal(never.requests().size(), 3U);

  const WsServer later({{.refusal = reply("500 Internal Server Error", "", "{}")},
                        busy,
                        {.play = [](Socket& socket) { socket.close(4401); }}});
  same(read_all(open(options_for(later), trades)), {revoked});
}

TEST(a_first_opening_has_the_deadline_of_a_call) {
  const WsServer server(
      {{.refusal = reply("503 Service Unavailable", "Retry-After: 3600\r\n", "")}});
  auto stream = open(options_for(server), trades);
  const auto start = steady_clock::now();
  check::equal(check::error<flow::ApiError>(stream.next().value()).status, 503);
  check::that(steady_clock::now() - start < milliseconds(1000), "it waited");

  const Listener silent;
  auto options = fast(nullptr);
  options.base_url = silent.url();
  options.deadline = milliseconds(100);
  auto hung = open(options, trades);
  check::error<flow::DeadlineExceeded>(hung.next().value());
}

TEST(silence_loses_the_connection_and_a_ping_does_not) {
  WsServer server({{.play =
                        [](Socket& socket) {
                          expect(socket, subscribe_trades);
                          socket.text(snapshot("trades:ETH", "e", 7));
                          for (int i = 0; i < 4; ++i) {
                            std::this_thread::sleep_for(milliseconds(100));
                            socket.frame(0x89, "ping");
                            const auto pong = socket.read();
                            check::that(pong && pong->first == 0x8A && pong->second == "ping",
                                        "the pong");
                          }
                          socket.text(update("trades:ETH", "e", 8));
                          socket.wait_for_close();
                        }},
                   {.play = [](Socket& socket) { socket.close(4401); }}});
  const auto found = read_all(open(options_for(server), trades, {}, milliseconds(250)));
  server.verify();
  same(found, {"snapshot trades:ETH e 7", "update trades:ETH e 8",
               "disconnected: no frame in 250 ms", revoked});
}

TEST(a_stopped_process_reads_what_arrived_meanwhile) {
  // The handler stops only the thread of the client, and the server goes on.
  const auto before = std::signal(SIGUSR1, [](int) {
    const timespec half{.tv_sec = 0, .tv_nsec = 500'000'000};
    nanosleep(&half, nullptr);
  });
  const auto client = pthread_self();
  const WsServer server({{.play = [client](Socket& socket) {
    expect(socket, subscribe_trades);
    socket.text(snapshot("trades:ETH", "e", 7));
    std::this_thread::sleep_for(milliseconds(50));
    pthread_kill(client, SIGUSR1);
    std::this_thread::sleep_for(milliseconds(250));
    socket.text(update("trades:ETH", "e", 8));
    socket.wait_for_close();
  }}});
  auto stream = open(options_for(server), trades, {}, milliseconds(200));
  check::ok(stream.next().value());
  const auto message = check::ok(stream.next().value());
  static_cast<void>(std::signal(SIGUSR1, before));
  check::that(std::holds_alternative<flow::TradesUpdate>(message), "the update");
}

TEST(the_time_of_the_caller_is_not_silence) {
  const WsServer server({{.play = [](Socket& socket) {
    socket.text(snapshot("trades:ETH", "e", 7));
    std::this_thread::sleep_for(milliseconds(400));
    socket.text(update("trades:ETH", "e", 8));
    socket.wait_for_close();
  }}});
  auto stream = open(options_for(server), trades, {}, milliseconds(200));
  check::ok(stream.next().value());
  std::this_thread::sleep_for(milliseconds(300));
  const auto message = check::ok(stream.next().value());
  check::that(std::holds_alternative<flow::TradesUpdate>(message), "the update");
}

TEST(a_busy_close_waits_what_the_last_error_said_or_a_minute) {
  for (const std::string delay : {"1500", "null"}) {
    const WsServer server({{.play = [&](Socket& socket) {
      socket.text(stream_error("null", "rate_limited", true, delay));
      socket.close(4429);
      socket.wait_for_close();
    }}});
    std::stop_source stop;
    auto stream = open(options_for(server), trades, stop.get_token());
    const auto message = check::ok(stream.next().value());
    const auto& lost = std::get<flow::Disconnected>(message);
    check::equal(std::get<flow::StreamClosed>(lost.error).code, 4429);
    check::equal(lost.retry_in_ms, delay == "null" ? 60'000 : 1500);
    // A stop ends the wait too.
    const std::jthread later([&stop] {
      std::this_thread::sleep_for(milliseconds(50));
      stop.request_stop();
    });
    const auto start = steady_clock::now();
    check::error<flow::Cancelled>(stream.next().value());
    check::that(steady_clock::now() - start < milliseconds(1000), "it was slow to stop");
  }
}

TEST(a_failed_send_does_not_discard_what_came_before_the_close) {
  std::vector<flow::Subscription> many;
  many.reserve(300);
  for (int i = 0; i < 300; ++i) {
    many.push_back({.channel = Channel::trades, .market = std::format("M{}", i)});
  }
  for (int i = 0; i < 20; ++i) {
    // The server closes at once, while the client still sends its requests. It writes only once:
    // Linux discards what a server that closes did not send yet.
    const WsServer server({{.play = [](Socket& socket) {
      socket.frames({{0x81, stream_error("null", "rate_limited", true, "1500")},
                     {0x88, Socket::code_of(4429)}});
    }}});
    auto stream = open(options_for(server), many);
    const auto message = check::ok(stream.next().value());
    const auto& lost = std::get<flow::Disconnected>(message);
    check::equal(to_string(lost.error), "the server closed the stream with 4429");
    check::equal(lost.retry_in_ms, 1500);
  }
}

TEST(a_failed_pong_does_not_end_the_reading) {
  for (int i = 0; i < 20; ++i) {
    const WsServer server({{.play = [](Socket& socket) {
      socket.read_text(); // Closing with something unread is a reset, which discards the frames.
      std::vector<std::pair<unsigned, std::string>> all(200, {0x89, "ping"});
      all.emplace_back(0x81, stream_error("null", "rate_limited", true, "1500"));
      all.emplace_back(0x88, Socket::code_of(4429));
      socket.frames(all);
    }}});
    auto stream = open(options_for(server), trades);
    const auto message = check::ok(stream.next().value());
    const auto& lost = std::get<flow::Disconnected>(message);
    check::equal(to_string(lost.error), "the server closed the stream with 4429");
    check::equal(lost.retry_in_ms, 1500);
  }
}

std::string busy(const std::string& quota) {
  return reply("429 Too Many Requests", "Retry-After: 1\r\n" + quota, "{}");
}
const std::string used = "X-Quota-Remaining: 0\r\n";
const std::string left = "X-Quota-Remaining: 3\r\n";

TEST(a_used_quota_ends_the_stream_at_the_first_opening) {
  WsServer server({{.refusal = busy(used)}});
  auto stream = open(options_for(server), trades);
  const auto error = check::error<flow::ApiError>(stream.next().value());
  check::contains(error.message, "requests of the day");
  check::that(!error.retryable && !error.code, "it is final and has no code");
  check::equal(error.limits.quota_remaining.value_or(-1), 0);
  check::that(!stream.next(), "it is the end");
  check::equal(server.requests().size(), 1U);
}

TEST(a_used_quota_ends_the_stream_after_a_loss) {
  WsServer server({{.play =
                        [](Socket& socket) {
                          socket.close(1001);
                          socket.wait_for_close();
                        }},
                   {.refusal = busy(used)}});
  same(read_all(open(options_for(server), trades)),
       {"disconnected: the server closed the stream with 1001",
        "error: 429 without a code: the key used its requests of the day"});
  check::equal(server.requests().size(), 2U);
}

TEST(a_429_with_quota_left_or_unknown_is_tried_again) {
  const Step lose{.play = [](Socket& socket) {
    socket.close(1001);
    socket.wait_for_close();
  }};
  const Step end{.play = [](Socket& socket) { socket.close(4401); }};
  WsServer server(
      {{.refusal = busy(left)}, lose, {.refusal = busy(left)}, {.refusal = busy("")}, end});
  const auto start = steady_clock::now();
  const std::string refused =
      "disconnected: 429 without a code: the opening of the stream was refused";
  same(read_all(open(options_for(server), trades)),
       {"disconnected: the server closed the stream with 1001", refused, refused, revoked});
  check::that(steady_clock::now() - start >= milliseconds(3000), "it did not wait Retry-After");
  check::equal(server.requests().size(), 5U);
}

TEST(a_book_subscribes_again_after_a_loss) {
  const std::string book =
      R"({"book":{"event_ms":1,"received_ms":2,"bids":[{"price":"9.50","size":"1","orders":null}],)"
      R"("asks":[]}})";
  WsServer server({{.play =
                        [&](Socket& socket) {
                          expect(socket, subscribe_book);
                          socket.text(snapshot("book:ETH", "a", 3, R"({"book":null})"));
                          socket.text(update("book:ETH", "a", 4, book));
                        }}, // No close frame.
                   {.play = [&](Socket& socket) {
                     expect(socket, subscribe_book);
                     socket.text(snapshot("book:ETH", "b", 0, book));
                     socket.close(4401);
                     socket.wait_for_close();
                   }}});
  const auto found = read_all(open(options_for(server), books));
  server.verify();
  check::equal(found.size(), 5U);
  check::that(found[2].starts_with("disconnected: "), found[2]);
  auto others = found;
  others.erase(others.begin() + 2);
  same(others, {"snapshot book:ETH a 3 none", "update book:ETH a 4 9.50",
                "snapshot book:ETH b 0 9.50", revoked});
}

TEST(a_retryable_error_asks_again_without_stopping_the_others) {
  steady_clock::time_point refused_at;
  WsServer server({{.play = [&](Socket& socket) {
    expect(socket, subscribe_trades);
    expect(socket, R"({"op":"subscribe","id":"2","channel":"book","market":"ETH"})");
    refused_at = steady_clock::now();
    socket.text(stream_error(R"("1")", "unavailable", true, "200"));
    socket.text(snapshot("book:ETH", "b", 0, R"({"book":null})"));
    expect(socket, R"({"op":"subscribe","id":"3","channel":"trades","market":"ETH"})");
    check::that(steady_clock::now() - refused_at >= milliseconds(200), "it did not wait");
    socket.text(snapshot("trades:ETH", "e", 1));
    socket.close(4401);
    socket.wait_for_close();
  }}});
  const auto found = read_all(open(options_for(server), {trades[0], books[0]}));
  server.verify();
  same(found, {"snapshot book:ETH b 0 none", "snapshot trades:ETH e 1", revoked});
}

TEST(a_refused_stream_is_not_asked_again) {
  WsServer server({{.play =
                        [](Socket& socket) {
                          expect(socket, subscribe_trades);
                          socket.read_text();
                          socket.text(stream_error(R"("2")", "delisted_market", false, "null"));
                          socket.close(1012);
                          socket.wait_for_close();
                        }},
                   {.play = [](Socket& socket) {
                     expect(socket, subscribe_trades);
                     socket.text(stream_error(R"("1")", "unknown_market", false, "null"));
                     socket.wait_for_close();
                   }}});
  const auto found = read_all(open(options_for(server), {trades[0], books[0]}));
  server.verify();
  same(found,
       {"refused book:ETH delisted_market", "disconnected: the server closed the stream with 1012",
        "refused trades:ETH unknown_market"});
}

TEST(a_stream_resumes_once_and_an_expired_one_can_give_a_snapshot) {
  WsServer server({{.play = [](Socket& socket) {
    expect(socket, subscribe_trades);
    socket.text(snapshot("trades:ETH", "e", 1));
    socket.text(update("trades:ETH", "e", 3));
    socket.text(update("trades:ETH", "e", 4));
    expect(socket, R"({"op":"resume","id":"2","stream":"trades:ETH","epoch":"e","after":1})");
    socket.text(stream_error(R"("2")", "resume_expired", false, "null"));
    socket.text(update("trades:ETH", "e", 2));
    socket.text(snapshot("trades:ETH", "e", 4));
    socket.close(4400);
    // Nothing else came before the goodbye.
    const auto last = socket.read();
    check::that(!last || last->first == 0x88, "the client sent more");
  }}});
  const auto found = read_all(open(options_for(server), trades));
  server.verify();
  same(found, {"snapshot trades:ETH e 1", "snapshot trades:ETH e 4",
               "error: the server closed the stream with 4400"});
}

TEST(after_a_good_opening_it_tries_until_a_final_answer) {
  const Step busy{.refusal = reply("503 Service Unavailable", "Retry-After: 0\r\n", "{}")};
  const WsServer server({{.play =
                              [](Socket& socket) {
                                socket.close(1001);
                                socket.wait_for_close();
                              }},
                         busy,
                         busy,
                         busy,
                         busy,
                         busy,
                         {.refusal = reply("401 Unauthorized", "", "{}")}});
  const auto found = read_all(open(options_for(server), trades));
  check::equal(found.size(), 7U);
  for (std::size_t i = 1; i < 6; ++i) {
    check::contains(found[i], "disconnected: 503");
  }
  check::contains(found[6], "error: 401");
}

TEST(a_loss_does_not_shorten_the_wait_of_a_subscription) {
  steady_clock::time_point refused_at;
  WsServer server({{.play =
                        [&](Socket& socket) {
                          expect(socket, subscribe_trades);
                          refused_at = steady_clock::now();
                          socket.text(stream_error(R"("1")", "unavailable", true, "300"));
                          socket.close(1001);
                          socket.wait_for_close();
                        }},
                   {.play = [&](Socket& socket) {
                     expect(socket, subscribe_trades);
                     check::that(steady_clock::now() - refused_at >= milliseconds(300),
                                 "it did not wait");
                     socket.text(snapshot("trades:ETH", "e", 1));
                     socket.close(4401);
                     socket.wait_for_close();
                   }}});
  const auto found = read_all(open(options_for(server), trades));
  server.verify();
  check::equal(found.size(), 3U);
  check::equal(found[1], std::string("snapshot trades:ETH e 1"));
}

TEST(the_waits_grow_until_a_connection_lasts) {
  const auto good = [](milliseconds lasts) {
    return Step{.play = [lasts](Socket& socket) {
      socket.text(snapshot("trades:ETH", "e", 1));
      std::this_thread::sleep_for(lasts);
      socket.close(1000);
      socket.wait_for_close();
    }};
  };
  std::vector<Step> steps(8, good(milliseconds(0)));
  steps.push_back(good(milliseconds(450)));
  const WsServer server(std::move(steps));
  auto options = options_for(server);
  options.retry.base = milliseconds(10);
  options.retry.cap = milliseconds(400);
  auto stream = open(options, trades);
  std::vector<std::int64_t> waits;
  while (waits.size() < 9) {
    const auto message = check::ok(stream.next().value());
    if (const auto* lost = std::get_if<flow::Disconnected>(&message)) {
      waits.push_back(lost->retry_in_ms);
    }
  }
  const std::vector<std::int64_t> most{20, 40, 80, 160, 320, 400, 400, 400, 20};
  for (std::size_t i = 0; i < waits.size(); ++i) {
    check::that(waits[i] >= 10 && waits[i] <= most[i], std::format("wait {}: {}", i, waits[i]));
  }
  // They are random: three small ones in a row by chance happen once in 60,000 runs.
  check::that(std::max({waits[5], waits[6], waits[7]}) > 20, "the waits did not grow");
}

TEST(a_message_that_breaks_the_contract_ends_the_stream) {
  for (const auto& text :
       {std::string(R"({"type":"heartbeat"})"), std::string("[]"), std::string(R"({"type":1})"),
        snapshot("trades:ETH", "e", 1, R"({"book":null})"),
        update("trades:ETH", "e", 1, R"({"trades":[{"price":1.5}]})"),
        std::string(R"({"type":"error","id":null,"stream":null,"error":{}})")}) {
    const WsServer server({{.play = [&](Socket& socket) {
      socket.text(text);
      socket.wait_for_close();
    }}});
    auto stream = open(options_for(server), trades);
    check::that(!check::error<flow::ProtocolError>(stream.next().value()).retryable, "it is final");
    check::that(!stream.next(), "it is the end");
  }
}

TEST(a_message_in_parts_is_one_and_a_large_one_is_an_error) {
  const WsServer server({{.play = [](Socket& socket) {
    const auto text = snapshot("trades:ETH", "e", 1);
    socket.frame(0x01, text.substr(0, 20));
    socket.frame(0x89, "");
    socket.frame(0x80, text.substr(20));
    socket.text(snapshot("trades:other", "e", 1));
    socket.frame(0x01, std::string(600, ' '));
    socket.frame(0x80, std::string(401, ' '));
    socket.wait_for_close();
  }}});
  same(read_all(open(options_for(server), trades)),
       {"snapshot trades:ETH e 1", "error: a message exceeds 1000 bytes"});
}

TEST(a_stop_ends_a_read) {
  const WsServer server({{.play = [](Socket& socket) {
    socket.text(snapshot("trades:ETH", "e", 1));
    socket.wait_for_close();
  }}});
  std::stop_source stop;
  auto stream = open(options_for(server), trades, stop.get_token());
  check::ok(stream.next().value());
  steady_clock::time_point asked;
  const std::jthread later([&] {
    std::this_thread::sleep_for(milliseconds(50));
    asked = steady_clock::now();
    stop.request_stop();
  });
  check::error<flow::Cancelled>(stream.next().value());
  check::that(steady_clock::now() - asked < milliseconds(500), "it was slow to stop");
  check::that(!stream.next(), "it is the end");
}

TEST(a_stream_can_be_dropped_at_once) {
  bool goodbye = false;
  {
    WsServer server({{.play = [&](Socket& socket) {
      expect(socket, subscribe_trades);
      socket.text(snapshot("trades:ETH", "e", 1));
      const auto last = socket.read();
      goodbye = last && last->first == 0x88;
      // It never answers the close.
      socket.wait_for_close();
    }}});
    auto stream = open(options_for(server), trades);
    check::ok(stream.next().value());
    const auto start = steady_clock::now();
    {
      const auto gone = std::move(stream);
    }
    check::that(steady_clock::now() - start < milliseconds(200), "it waited for the server");
    std::this_thread::sleep_for(milliseconds(50));
    server.verify();
  }
  check::that(goodbye, "a close frame");
}

} // namespace
