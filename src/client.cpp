#include "flow/client.hpp"

#include "decode.hpp"
#include "http.hpp"
#include "stream_reader.hpp"

#include <algorithm>
#include <format>

namespace flow {
namespace {

using detail::Fields;
using detail::Query;

std::unexpected<Error> refused(std::string message) {
  return std::unexpected<Error>(InvalidArgument{std::move(message)});
}

/// Builds a query and keeps its first wrong argument.
class QueryBuilder {
public:
  QueryBuilder& text(std::string_view name, const std::optional<std::string>& value,
                     std::int64_t longest) {
    if (value) {
      if (auto wrong = detail::wrong_text(name, *value, longest)) {
        check(false, *std::move(wrong));
      }
      query_.emplace_back(name, *value);
    }
    return *this;
  }

  QueryBuilder& window(std::optional<std::int64_t> from, std::optional<std::int64_t> to) {
    time("from", from);
    time("to", to);
    check(!from || !to || *from < *to, "from_ms must be before to_ms");
    return *this;
  }

  QueryBuilder& limit(std::optional<std::int64_t> value) {
    if (value) {
      check(*value >= 1, "limit must be 1 or more");
      query_.emplace_back("limit", std::to_string(*value));
    }
    return *this;
  }

  Result<Query> build() {
    if (wrong_) {
      return refused(*wrong_);
    }
    return std::move(query_);
  }

private:
  void time(std::string_view name, std::optional<std::int64_t> value) {
    if (value) {
      check(*value >= 0 && *value <= detail::max_integer,
            std::format("{}_ms must be UTC milliseconds from 0 to 2^53 - 1", name));
      query_.emplace_back(name, std::to_string(*value));
    }
  }

  void check(bool correct, std::string message) {
    if (!correct && !wrong_) {
      wrong_ = std::move(message);
    }
  }

  Query query_;
  std::optional<std::string> wrong_;
};

QueryBuilder list_query(std::string_view market, const ListOptions& options) {
  QueryBuilder query;
  query.text("market", std::string(market), 64)
      .window(options.from_ms, options.to_ms)
      .limit(options.limit)
      .text("cursor", options.cursor, 512);
  return query;
}

template <class T> Page<T> read_page(const Fields& f, const std::string& name, Limits limits) {
  const bool events = name == "events";
  return {
      .meta = detail::read<Meta>(f.child("meta")),
      .market = events ? std::nullopt : std::optional(f.text("market")),
      .window = detail::read<Window>(f.child("window")),
      .coverage = detail::read<Coverage>(f.child("coverage")),
      .rows = f.rows<T>(name),
      .next_cursor = f.child("page").text_or_none("next"),
      .withheld = events ? std::optional(f.integer("withheld")) : std::nullopt,
      .limits = limits,
  };
}

} // namespace

template <class T>
Result<Page<T>> PagedRead<T>::read(const std::optional<std::string>& cursor,
                                   const std::stop_token& stop) const {
  if (!query_) {
    return std::unexpected(query_.error());
  }
  auto query = *query_;
  if (cursor) {
    std::erase_if(query, [](const auto& item) { return item.first == "cursor"; });
    query.emplace_back("cursor", *cursor);
  }
  const auto answer = http_->get(path_, query, stop);
  if (!answer) {
    return std::unexpected(answer.error());
  }
  return detail::decoded(
      [&] { return read_page<T>(Fields(answer->body, "answer"), name_, answer->limits); });
}

template class PagedRead<Trade>;
template class PagedRead<Book>;
template class PagedRead<Context>;
template class PagedRead<Candle>;
template class PagedRead<Funding>;
template class PagedRead<Event>;

Result<FlowClient> FlowClient::create(ApiKey key, ClientOptions options) {
  return detail::Http::create(std::move(key), std::move(options)).transform([](auto http) {
    return FlowClient(std::move(http));
  });
}

Result<FlowClient> FlowClient::create(std::string key, ClientOptions options) {
  return ApiKey::create(std::move(key)).and_then([&options](ApiKey checked) {
    return create(std::move(checked), std::move(options));
  });
}

Result<MarketList> FlowClient::markets(bool delisted, const std::stop_token& stop) const {
  const auto answer =
      http_->get("/markets", delisted ? Query{{"delisted", "true"}} : Query{}, stop);
  if (!answer) {
    return std::unexpected(answer.error());
  }
  return detail::decoded([&] {
    const Fields f(answer->body, "answer");
    return MarketList{
        .meta = detail::read<Meta>(f.child("meta")),
        .catalog_ms = f.integer("catalog_ms"),
        .markets = f.rows<Market>("markets"),
        .limits = answer->limits,
    };
  });
}

Result<CoverageReport> FlowClient::coverage(std::string_view market, const WindowOptions& options,
                                            const std::stop_token& stop) const {
  const auto query = QueryBuilder()
                         .text("market", std::string(market), 64)
                         .window(options.from_ms, options.to_ms)
                         .build();
  if (!query) {
    return std::unexpected(query.error());
  }
  const auto answer = http_->get("/coverage", *query, stop);
  if (!answer) {
    return std::unexpected(answer.error());
  }
  return detail::decoded([&] {
    const Fields f(answer->body, "answer");
    return CoverageReport{
        .meta = detail::read<Meta>(f.child("meta")),
        .market = f.text("market"),
        .window = detail::read<Window>(f.child("window")),
        .datasets = f.rows<Coverage>("datasets"),
        .limits = answer->limits,
    };
  });
}

PagedRead<Trade> FlowClient::trades(std::string_view market, const ListOptions& options) const {
  return {http_, "/history/trades", "trades", list_query(market, options).build()};
}

PagedRead<Book> FlowClient::books(std::string_view market, const ListOptions& options) const {
  return {http_, "/history/book", "books", list_query(market, options).build()};
}

PagedRead<Context> FlowClient::contexts(std::string_view market, const ListOptions& options) const {
  return {http_, "/history/contexts", "contexts", list_query(market, options).build()};
}

PagedRead<Candle> FlowClient::candles(std::string_view market, std::string_view interval,
                                      const ListOptions& options) const {
  return {http_, "/history/candles", "candles",
          list_query(market, options).text("interval", std::string(interval), 16).build()};
}

PagedRead<Funding> FlowClient::funding(std::string_view market, const ListOptions& options) const {
  return {http_, "/history/funding", "funding", list_query(market, options).build()};
}

PagedRead<Event> FlowClient::events(const EventOptions& options) const {
  return {http_, "/events", "events",
          QueryBuilder()
              .text("market", options.market, 64)
              .text("kind", options.kind, 64)
              .window(options.from_ms, options.to_ms)
              .limit(options.limit)
              .text("cursor", options.cursor, 512)
              .build()};
}

Result<EventAnswer> FlowClient::event(std::string_view event_id,
                                      const std::stop_token& stop) const {
  if (const auto checked = QueryBuilder().text("event_id", std::string(event_id), 96).build();
      !checked) {
    return std::unexpected(checked.error());
  }
  if (event_id == "." || event_id == "..") {
    return refused("event_id is not an identifier");
  }
  const auto answer = http_->get("/events/" + detail::percent_encode(event_id), {}, stop);
  if (!answer) {
    return std::unexpected(answer.error());
  }
  return detail::decoded([&] {
    const Fields f(answer->body, "answer");
    return EventAnswer{
        .meta = detail::read<Meta>(f.child("meta")),
        .event = detail::read<Event>(f.child("event")),
        .limits = answer->limits,
    };
  });
}

Stream FlowClient::stream(std::vector<Subscription> subscriptions, std::stop_token stop) const {
  return Stream(
      std::make_unique<detail::StreamReader>(http_, std::move(subscriptions), std::move(stop)));
}

} // namespace flow
