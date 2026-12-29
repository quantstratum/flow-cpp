#include "fake.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <nlohmann/json.hpp>
#include <set>

/// Every REST example of the contract, through the public client. CONTRACT names its commit. The
/// stream-*.json are skipped, since the stream comes later.
namespace {

using nlohmann::json;
using Answers = std::vector<flow::Result<flow::HttpResponse>>;

const std::string base = "https://flow.test/api/v1";

// The models as JSON again, to compare them with the body and to find a value by its path.

json shown(const flow::Decimal& value) {
  return value.to_string();
}

template <class T> json shown(const T& value) {
  return value;
}

template <class T> json shown(const std::optional<T>& value) {
  return value ? shown(*value) : json(nullptr);
}

template <class T> json shown(const std::map<std::string, T>& values) {
  auto result = json::object();
  for (const auto& [name, value] : values) {
    result[name] = shown(value);
  }
  return result;
}

template <class T> json shown(const std::vector<T>& rows);

json shown(const flow::Meta& m) {
  return {{"request_id", m.request_id},
          {"generated_ms", m.generated_ms},
          {"source", m.source},
          {"calculation", shown(m.calculation)}};
}

json shown(const flow::Window& w) {
  return {{"from_ms", w.from_ms}, {"to_ms", w.to_ms}};
}

json shown(const flow::Gap& g) {
  return {{"from_ms", g.from_ms}, {"to_ms", g.to_ms}, {"reason", g.reason}};
}

json shown(const flow::Unexamined& u) {
  return {{"kind", u.kind}, {"from_ms", u.from_ms}, {"to_ms", u.to_ms}, {"reason", u.reason}};
}

json shown(const flow::Coverage& c) {
  json result{{"dataset", c.dataset},
              {"complete", c.complete},
              {"through_ms", shown(c.through_ms)},
              {"gaps", shown(c.gaps)}};
  if (c.not_examined) {
    result["not_examined"] = shown(*c.not_examined);
  }
  return result;
}

json shown(const flow::Market& m) {
  return {{"market", m.market},    {"kind", m.kind},   {"dex", m.dex},
          {"base", m.base},        {"quote", m.quote}, {"size_decimals", m.size_decimals},
          {"delisted", m.delisted}};
}

json shown(const flow::Trade& t) {
  return {{"event_ms", t.event_ms}, {"received_ms", t.received_ms}, {"trade_id", t.trade_id},
          {"side", t.side},         {"price", shown(t.price)},      {"size", shown(t.size)}};
}

json shown(const flow::Level& l) {
  return {{"price", shown(l.price)}, {"size", shown(l.size)}, {"orders", shown(l.orders)}};
}

json shown(const flow::Book& b) {
  return {{"event_ms", b.event_ms},
          {"received_ms", b.received_ms},
          {"bids", shown(b.bids)},
          {"asks", shown(b.asks)}};
}

json shown(const flow::Context& c) {
  return {{"received_ms", c.received_ms},
          {"mark", shown(c.mark)},
          {"oracle", shown(c.oracle)},
          {"open_interest", shown(c.open_interest)},
          {"funding_hourly", shown(c.funding_hourly)},
          {"volume_24h", shown(c.volume_24h)},
          {"unavailable", shown(c.unavailable)}};
}

json shown(const flow::Candle& c) {
  return {{"open_ms", c.open_ms},      {"close_ms", c.close_ms},
          {"open", shown(c.open)},     {"high", shown(c.high)},
          {"low", shown(c.low)},       {"close", shown(c.close)},
          {"volume", shown(c.volume)}, {"volume_quote", shown(c.volume_quote)},
          {"trades", c.trades},        {"partial", c.partial}};
}

json shown(const flow::Funding& f) {
  return {{"event_ms", f.event_ms},
          {"rate_hourly", shown(f.rate_hourly)},
          {"premium", shown(f.premium)}};
}

json shown(const flow::Event& e) {
  return {{"id", e.id},
          {"market", e.market},
          {"kind", e.kind},
          {"rule", e.rule},
          {"state", e.state},
          {"start_ms", e.start_ms},
          {"end_ms", e.end_ms},
          {"known_ms", e.known_ms},
          {"parameters", shown(e.parameters)},
          {"metrics", shown(e.metrics)}};
}

template <class T> json shown(const std::vector<T>& rows) {
  auto result = json::array();
  for (const auto& row : rows) {
    result.push_back(shown(row));
  }
  return result;
}

/// What a call gave: the answer as JSON, with the name of its list.
struct Read {
  json answer;
  std::string list;
  flow::Limits limits;
};

template <class T>
flow::Result<Read> page(const flow::PagedRead<T>& read, const std::string& list, bool all) {
  if (all) {
    int pages = 0;
    for (const auto& next : read.pages()) {
      if (!next) {
        return std::unexpected(next.error());
      }
      ++pages;
    }
    check::equal(pages, 2);
    return Read{};
  }
  return read.page().transform([&](const flow::Page<T>& p) {
    json answer{{"meta", shown(p.meta)},
                {"window", shown(p.window)},
                {"coverage", shown(p.coverage)},
                {list, shown(p.rows)},
                {"page", {{"next", shown(p.next_cursor)}}}};
    if (p.market) {
      answer["market"] = *p.market;
    }
    if (p.withheld) {
      answer["withheld"] = *p.withheld;
    }
    return Read{.answer = answer, .list = list, .limits = p.limits};
  });
}

/// Calls the operation of a path. With `all` it reads every page.
flow::Result<Read> call(const flow::FlowClient& flow, const std::string& path, json query,
                        bool all = false) {
  const auto take = [&query]<class T>(const char* name, std::optional<T>& into) {
    if (query.contains(name)) {
      into = query[name].get<T>();
      query.erase(name);
    }
  };
  std::optional<std::string> market;
  std::optional<std::string> interval;
  std::optional<std::string> kind;
  std::optional<bool> delisted;
  flow::ListOptions o;
  take("market", market);
  take("interval", interval);
  take("kind", kind);
  take("delisted", delisted);
  take("from", o.from_ms);
  take("to", o.to_ms);
  take("limit", o.limit);
  take("cursor", o.cursor);
  check::that(query.empty(), "unknown parameters: " + query.dump());

  const std::string one_event = "/events/";
  if (path.starts_with(one_event)) {
    return flow.event(path.substr(one_event.size())).transform([](const flow::EventAnswer& a) {
      return Read{.answer = {{"meta", shown(a.meta)}, {"event", shown(a.event)}},
                  .list = {},
                  .limits = a.limits};
    });
  }
  if (path == "/markets") {
    return flow.markets(delisted.value_or(false)).transform([](const flow::MarketList& a) {
      return Read{.answer = {{"meta", shown(a.meta)},
                             {"catalog_ms", a.catalog_ms},
                             {"markets", shown(a.markets)}},
                  .list = "markets",
                  .limits = a.limits};
    });
  }
  if (path == "/events") {
    return page(flow.events({.market = market,
                             .kind = kind,
                             .from_ms = o.from_ms,
                             .to_ms = o.to_ms,
                             .limit = o.limit,
                             .cursor = o.cursor}),
                "events", all);
  }
  const auto key = market.value();
  if (path == "/coverage") {
    return flow.coverage(key, {.from_ms = o.from_ms, .to_ms = o.to_ms})
        .transform([](const flow::CoverageReport& a) {
          return Read{.answer = {{"meta", shown(a.meta)},
                                 {"market", a.market},
                                 {"window", shown(a.window)},
                                 {"datasets", shown(a.datasets)}},
                      .list = "datasets",
                      .limits = a.limits};
        });
  }
  if (path == "/history/trades") {
    return page(flow.trades(key, o), "trades", all);
  }
  if (path == "/history/book") {
    return page(flow.books(key, o), "books", all);
  }
  if (path == "/history/contexts") {
    return page(flow.contexts(key, o), "contexts", all);
  }
  if (path == "/history/candles") {
    return page(flow.candles(key, interval.value(), o), "candles", all);
  }
  if (path == "/history/funding") {
    return page(flow.funding(key, o), "funding", all);
  }
  throw check::Failure("unknown path " + path);
}

std::string decoded(std::string_view text) {
  std::string result;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '%') {
      result += static_cast<char>(std::stoi(std::string(text.substr(i + 1, 2)), nullptr, 16));
      i += 2;
    } else {
      result += text[i];
    }
  }
  return result;
}

/// The query of an address, each value as text.
std::map<std::string, std::string> query_of(const std::string& url) {
  std::map<std::string, std::string> result;
  auto start = url.find('?');
  while (start != std::string::npos) {
    const auto end = url.find('&', start + 1);
    const auto item = std::string_view(url).substr(start + 1, end - start - 1);
    const auto equals = item.find('=');
    check::that(result.emplace(item.substr(0, equals), decoded(item.substr(equals + 1))).second,
                "a parameter is twice in " + url);
    start = end;
  }
  return result;
}

std::map<std::string, std::string> texts(const json& query) {
  std::map<std::string, std::string> result;
  for (const auto& [name, value] : query.items()) {
    result[name] = value.is_string() ? value.get<std::string>() : value.dump();
  }
  return result;
}

flow::HttpResponse prepared(const json& response) {
  return answer(response.at("status"), response.at("body"), response.at("headers"));
}

/// Everything of the first is in the second, which can have more fields.
void check_part(const json& part, const json& whole, const std::string& path) {
  if (part.is_object() && whole.is_object()) {
    for (const auto& [name, value] : part.items()) {
      const auto inner = std::format("{}.{}", path, name);
      check::that(whole.contains(name), inner + " is not in the body");
      check_part(value, whole[name], inner);
    }
  } else if (part.is_array() && whole.is_array()) {
    check::equal(part.size(), whole.size());
    for (std::size_t i = 0; i < part.size(); ++i) {
      check_part(part[i], whole[i], std::format("{}.{}", path, i));
    }
  } else {
    check::that(part == whole, path + ": " + part.dump() + " is not " + whole.dump());
  }
}

/// Compares every key of what is expected, and fails with one that it does not know.
void check_ok(const Read& read, const json& expected) {
  check::equal(read.limits.quota_reset_ms.value_or(0), 1798416000000);
  const auto& answer = read.answer;
  for (const auto& [name, value] : expected.items()) {
    if (name == "rows") {
      check::equal(answer.at(read.list).size(), value.get<std::size_t>());
    } else if (name == "end") {
      check::equal(answer.at("page").at("next").is_null(), value.get<bool>());
    } else if (name == "complete") {
      check::that(answer.at("coverage").at("complete") == value, "complete");
    } else if (name == "gaps") {
      check::equal(answer.at("coverage").at("gaps").size(), value.get<std::size_t>());
    } else if (name == "values") {
      for (const auto& [path, wanted] : value.items()) {
        auto pointer = "/" + path;
        std::ranges::replace(pointer, '.', '/');
        const auto& found = answer.at(json::json_pointer(pointer));
        check::that(found == wanted, path + ": " + found.dump() + " is not " + wanted.dump());
      }
    } else {
      // The caller compares these.
      const std::set<std::string> others{"result", "next_query", "attempts", "waits_ms"};
      check::that(others.contains(name), "unknown key in expected: " + name);
    }
  }
}

void check_error(const flow::Error& error, const json& expected) {
  const auto* api = std::get_if<flow::ApiError>(&error);
  const auto* protocol = std::get_if<flow::ProtocolError>(&error);
  check::that(api != nullptr || protocol != nullptr, to_string(error));
  for (const auto& [name, value] : expected.items()) {
    if (name == "retryable") {
      check::equal(api != nullptr ? api->retryable : protocol->retryable, value.get<bool>());
    } else if (name == "status") {
      check::equal(api != nullptr ? api->status : 200, value.get<int>());
    } else if (name == "code") {
      check::that(shown(api != nullptr ? api->code : std::nullopt) == value, "code");
    } else if (name == "retry_after_ms") {
      check::that(shown(api != nullptr ? api->retry_after_ms : std::nullopt) == value,
                  "retry_after_ms");
    } else {
      const std::set<std::string> others{"result", "attempts", "waits_ms"};
      check::that(others.contains(name), "unknown key in expected: " + name);
    }
  }
}

/// The headers of the example are not compared: a client always sends its key.
void check_request(const flow::HttpRequest& sent, const json& request) {
  // An HttpRequest is always a GET; a loopback test reads the method from the wire.
  check::that(request.at("method") == "GET", "method");
  check::equal(sent.url.substr(0, sent.url.find('?')),
               base + request.at("path").get<std::string>());
  check::that(query_of(sent.url) == texts(request.at("query")), "query of " + sent.url);
  if (request.contains("targets")) {
    const auto target = sent.url.substr(base.size());
    check::that(std::ranges::contains(request["targets"], json(target)), "target " + target);
  }
  check::equal(sent.key.header(), "Bearer qsk_example_not_a_real_key");
}

flow::FlowClient client(std::shared_ptr<FakeTransport> fake, flow::RetryPolicy retry) {
  return check::ok(
      flow::FlowClient::create("qsk_example_not_a_real_key",
                               {.base_url = base, .retry = retry, .transport = std::move(fake)}));
}

void run_rest(const json& example) {
  const auto& request = example.at("request");
  const auto& response = example.at("response");
  const auto& expected = example.at("expected");
  const std::string path = request.at("path");
  const auto fake = std::make_shared<FakeTransport>(Answers{prepared(response)});
  const auto read = call(client(fake, {.attempts = 1}), path, request.at("query"));
  check::equal(fake->seen.size(), 1U);
  check_request(fake->seen.at(0), request);
  if (expected.at("result") == "error") {
    check::that(!read.has_value(), "an error was expected");
    check_error(read.error(), expected);
    return;
  }
  check::that(expected.at("result") == "ok", "unknown result");
  const auto result = check::ok(read);
  check_ok(result, expected);
  const auto body = json::parse(response.at("body").get<std::string>());
  check_part(result.answer, body, "answer");

  if (expected.contains("next_query")) {
    auto last = body;
    last["page"]["next"] = nullptr;
    auto last_response = response;
    last_response["body"] = last.dump();
    const auto pages =
        std::make_shared<FakeTransport>(Answers{prepared(response), prepared(last_response)});
    check::ok(call(client(pages, {.attempts = 1}), path, request.at("query"), true));
    check::that(query_of(pages->seen.at(1).url) == texts(expected["next_query"]), "next_query");
  }
}

void run_retry(const json& example) {
  const auto& expected = example.at("expected");
  Answers answers;
  for (const auto& response : example.at("responses")) {
    answers.emplace_back(prepared(response));
  }
  const auto fake = std::make_shared<FakeTransport>(std::move(answers));
  const auto& request = example.at("request");
  const auto read = call(client(fake, {}), request.at("path"), request.at("query"));
  if (expected.at("result") == "error") {
    check::that(!read.has_value(), "an error was expected");
    check_error(read.error(), expected);
  } else {
    check_ok(check::ok(read), expected);
  }
  const auto& waits = expected.at("waits_ms");
  check::equal(fake->seen.size(), expected.at("attempts").get<std::size_t>());
  check::equal(waits.size() + 1, fake->seen.size());
  for (std::size_t i = 0; i < waits.size(); ++i) {
    check_request(fake->seen.at(i + 1), request);
    check::that(fake->times.at(i + 1) - fake->times.at(i) >=
                    std::chrono::milliseconds(waits[i].get<int>()),
                "it did not wait enough");
  }
}

TEST(the_kinds_that_were_not_examined) {
  std::ifstream file(std::filesystem::path(FLOW_FIXTURES) / "rest-events-kind-not-examined.json");
  const auto response = json::parse(file).at("response");
  const auto whole = json::parse(response.at("body").get<std::string>());
  const auto found = [&](const json& body) {
    auto changed = response;
    changed["body"] = body.dump();
    const auto fake = std::make_shared<FakeTransport>(Answers{prepared(changed)});
    const auto flow = client(fake, {});
    return check::ok(flow.events({.market = "SOL", .kind = "depth-shock"}).page()).coverage;
  };
  check::that(shown(found(whole)) == whole.at("coverage"), "one");
  auto none = whole;
  none["coverage"]["not_examined"] = json::array();
  check::that(shown(found(none)) == none.at("coverage"), "none");
  auto absent = whole;
  absent["coverage"].erase("not_examined");
  check::that(!found(absent).not_examined.has_value(), "absent");
}

/// One test for each file, and one for their number.
const bool registered = [] {
  const std::map<std::string, void (*)(const json&)> kinds{{"rest-", run_rest},
                                                           {"retry-", run_retry}};
  std::map<std::string, int> counts;
  for (const auto& entry : std::filesystem::directory_iterator(FLOW_FIXTURES)) {
    const auto name = entry.path().filename().string();
    for (const auto& [prefix, run] : kinds) {
      if (name.starts_with(prefix)) {
        ++counts[prefix];
        check::add(name, [path = entry.path(), run] {
          std::ifstream file(path);
          run(json::parse(file));
        });
      }
    }
  }
  check::add("the_examples_are_there", [counts] {
    check::equal(counts.at("rest-"), 41);
    check::equal(counts.at("retry-"), 2);
  });
  return true;
}();

} // namespace
