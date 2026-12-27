#include "fake.hpp"

namespace {

using flow::FlowClient;
using flow::InvalidArgument;
using flow::ProtocolError;

std::string with_next(const std::string& cursor) {
  auto page = quiet_page;
  const std::string null = R"("next":null)";
  return page.replace(page.find(null), null.size(), R"("next":")" + cursor + '"');
}

TEST(the_default_address_is_version_one_and_the_case_is_kept) {
  const auto fake = std::make_shared<FakeTransport>(
      std::vector{flow::Result<flow::HttpResponse>(answer(200, quiet_page))});
  const auto flow = check::ok(FlowClient::create(secret, {.transport = fake}));
  check::ok(flow.trades("xyz:NVDA").page());
  check::equal(fake->seen.at(0).url,
               "https://flow.quantstratum.com/api/v1/history/trades?market=xyz%3ANVDA");
}

TEST(the_pages_keep_the_other_parameters_and_end_with_a_null_cursor) {
  std::vector<flow::Result<flow::HttpResponse>> answers;
  for (auto body : {with_next("c1"), with_next("c/2"), quiet_page}) {
    const std::string rows = R"("trades":[])";
    answers.emplace_back(
        answer(200, body.replace(body.find(rows), rows.size(), R"("candles":[])")));
  }
  const auto fake = std::make_shared<FakeTransport>(std::move(answers));
  const auto flow = check::ok(FlowClient::create(secret, fast(fake)));
  int pages = 0;
  for (auto& page : flow.candles("ETH", "1m", {.limit = 7, .cursor = "c0"}).pages()) {
    // The iteration goes on although the caller takes the page.
    check::ok(std::move(page));
    ++pages;
  }
  check::equal(pages, 3);
  const std::string base = "https://flow.test/api/v1/history/candles?market=ETH&limit=7";
  check::equal(fake->seen.at(0).url, base + "&cursor=c0&interval=1m");
  check::equal(fake->seen.at(1).url, base + "&interval=1m&cursor=c1");
  check::equal(fake->seen.at(2).url, base + "&interval=1m&cursor=c%2F2");
}

TEST(a_repeated_cursor_stops_the_iteration) {
  const auto fake = std::make_shared<FakeTransport>(
      std::vector<flow::Result<flow::HttpResponse>>{answer(200, with_next("c1"))}, true);
  const auto flow = check::ok(FlowClient::create(secret, fast(fake)));
  std::vector<flow::Result<flow::Page<flow::Trade>>> pages;
  for (auto& page : flow.trades("ETH").pages()) {
    pages.push_back(std::move(page));
  }
  check::equal(pages.size(), 3U);
  check::that(pages[0].has_value() && pages[1].has_value(), "two pages came");
  const auto error = check::error<ProtocolError>(pages[2]);
  check::contains(error.message, "cursor");
  check::that(!error.retryable, "it is final");
  check::equal(fake->seen.size(), 2U);
  // The first cursor counts too.
  int elements = 0;
  for (const auto& page : flow.trades("ETH", {.cursor = "c1"}).pages()) {
    check::equal(page.has_value(), elements == 0);
    ++elements;
  }
  check::equal(elements, 2);
  check::equal(fake->seen.size(), 3U);
}

TEST(an_expired_cursor_ends_the_iteration_without_a_new_start) {
  const auto fake = std::make_shared<FakeTransport>(std::vector<flow::Result<flow::HttpResponse>>{
      answer(200, with_next("c1")),
      answer(410, R"({"request_id":"r","error":{"code":"cursor_expired","message":"m",)"
                  R"("retryable":false,"retry_after_ms":null,"details":{}}})")});
  const auto flow = check::ok(FlowClient::create(secret, fast(fake)));
  std::vector<flow::Result<flow::Page<flow::Trade>>> pages;
  for (auto& page : flow.trades("ETH").pages()) {
    pages.push_back(std::move(page));
  }
  check::equal(pages.size(), 2U);
  check::that(check::error<flow::ApiError>(pages[1]).code == "cursor_expired", "the code");
  check::equal(fake->seen.size(), 2U);
}

TEST(a_wrong_field_is_an_error_and_is_not_tried_again) {
  const auto fake = std::make_shared<FakeTransport>(
      std::vector<flow::Result<flow::HttpResponse>>{answer(200, R"({"meta": {}})")}, true);
  const auto flow = check::ok(FlowClient::create(secret, fast(fake)));
  const auto error = check::error<ProtocolError>(flow.trades("ETH").page());
  check::equal(error.message, "answer.meta.request_id is missing");
  check::that(!error.retryable, "it is final");
  check::equal(fake->seen.size(), 1U);
}

TEST(a_measure_of_an_event_can_be_a_word) {
  const auto fake =
      std::make_shared<FakeTransport>(std::vector<flow::Result<flow::HttpResponse>>{answer(
          200, R"({"meta":{"request_id":"r","generated_ms":5,"source":"computed",)"
               R"("calculation":"events@1"},"event":{"id":"j1-a","market":"ETH","kind":"k",)"
               R"("rule":"L1.1","state":"active","start_ms":1,"end_ms":2,"known_ms":3,)"
               R"("parameters":{},"metrics":{"reported_side":"sell","price_quote":"2999.10"}}})")});
  const auto flow = check::ok(FlowClient::create(secret, fast(fake)));
  const auto metrics = check::ok(flow.event("j1-a")).event.metrics;
  check::equal(metrics.at("reported_side"), "sell");
  check::that(!flow::Decimal::parse(metrics.at("reported_side")), "a word is not a decimal");
  check::equal(flow::Decimal::parse(metrics.at("price_quote")).value().to_string(), "2999.10");
}

TEST(an_event_id_is_one_segment) {
  const auto fake = std::make_shared<FakeTransport>(
      std::vector<flow::Result<flow::HttpResponse>>{answer(200, "{}")}, true);
  const auto flow = check::ok(FlowClient::create(secret, fast(fake)));
  check::error<ProtocolError>(flow.event("a/b?c"));
  for (const auto& id :
       {std::string(), std::string("."), std::string(".."), std::string(97, 'a')}) {
    check::contains(check::error<InvalidArgument>(flow.event(id)).message, "event_id");
  }
  check::equal(fake->seen.size(), 1U);
  check::equal(fake->seen.at(0).url, "https://flow.test/api/v1/events/a%2Fb%3Fc");
}

TEST(wrong_arguments_do_not_reach_the_service) {
  const auto fake = std::make_shared<FakeTransport>(
      std::vector<flow::Result<flow::HttpResponse>>{answer(200, "{}")}, true);
  const auto flow = check::ok(FlowClient::create(secret, fast(fake)));
  const auto refused = [](const auto& result, const std::string& part) {
    check::contains(check::error<InvalidArgument>(result).message, part);
  };
  refused(flow.trades("").page(), "market");
  refused(flow.trades(std::string(65, 'a')).page(), "market");
  refused(flow.trades("ETH", {.from_ms = 2, .to_ms = 2}).page(), "before");
  refused(flow.trades("ETH", {.from_ms = -1}).page(), "from_ms");
  refused(flow.trades("ETH", {.to_ms = 9'007'199'254'740'992}).page(), "to_ms");
  refused(flow.trades("ETH", {.limit = 0}).page(), "limit");
  refused(flow.trades("ETH", {.cursor = ""}).page(), "cursor");
  refused(flow.candles("ETH", "").page(), "interval");
  refused(flow.events({.kind = ""}).page(), "kind");
  refused(flow.coverage("ETH", {.from_ms = 3, .to_ms = 2}), "before");
  int elements = 0;
  for (const auto& page : flow.trades("").pages()) {
    refused(page, "market");
    ++elements;
  }
  check::equal(elements, 1);
  check::equal(fake->seen.size(), 0U);
}

TEST(a_market_is_counted_in_characters) {
  const auto fake = std::make_shared<FakeTransport>(
      std::vector<flow::Result<flow::HttpResponse>>{answer(200, quiet_page)}, true);
  const auto flow = check::ok(FlowClient::create(secret, fast(fake)));
  std::string market;
  for (int i = 0; i < 64; ++i) {
    market += "\u00e9";
  }
  check::ok(flow.trades(market).page());
  check::contains(fake->seen.at(0).url, "market=%C3%A9%C3%A9");
}

} // namespace
