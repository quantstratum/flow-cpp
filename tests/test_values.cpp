#include "check.hpp"
#include "decode.hpp"

#include <flow/flow.hpp>
#include <type_traits>

namespace {

using flow::Decimal;
using flow::ProtocolError;
using flow::detail::decode_json;
using flow::detail::decoded;
using flow::detail::Fields;
using nlohmann::json;

Decimal number(std::string_view text) {
  const auto value = Decimal::parse(text);
  check::that(value.has_value(), "not a decimal: " + std::string(text));
  return *value;
}

static_assert(!std::is_constructible_v<Decimal, double>);
static_assert(!std::is_convertible_v<Decimal, double>);

TEST(a_decimal_keeps_every_digit) {
  for (const auto* text :
       {"0", "0.0", "605.90", "2999.10", "-0.0001", "10", "100.00", "9999999999999999999",
        "10000000000000000000", "123456789012345678.000000000000000001",
        "99999999999999999999999999999999999999", "0.0000000000000000000000000000000000001"}) {
    check::equal(number(text).to_string(), text);
  }
}

TEST(a_negative_zero_is_zero) {
  check::equal(number("-0").to_string(), "0");
  check::equal(number("-0.00").to_string(), "0.00");
  check::that(!number("-0.0").is_negative(), "the sign of a zero");
}

TEST(decimals_compare_by_value) {
  check::that(number("2999.10") == number("2999.1"), "zeros at the end mean nothing");
  check::that(number("0.00") == number("0"), "zero");
  const std::vector<std::string> ordered{
      "-100", "-10.5", "-10.49", "-0.1", "0",  "0.01",  "0.1",
      "0.11", "0.2",   "1",      "9.99", "10", "10.01", "99999999999999999999999999999999999999"};
  for (std::size_t i = 0; i < ordered.size(); ++i) {
    for (std::size_t j = 0; j < ordered.size(); ++j) {
      check::that((number(ordered[i]) <=> number(ordered[j])) == (i <=> j),
                  ordered[i] + " and " + ordered[j]);
    }
  }
}

TEST(anything_but_a_plain_decimal_string_is_refused) {
  for (const auto& value : {json(1), json(1.5), json(true), json(nullptr), json(""), json(" 1"),
                            json("1\n"), json("+1"), json("01"), json(".5"), json("1."), json("-"),
                            json("--1"), json("1.2.3"), json("1e3"), json("NaN"), json("\u0661"),
                            json(std::string(39, '1')), json("0." + std::string(38, '1'))}) {
    const json row{{"size", value}};
    const auto read = decoded([&] { return Fields(row, "row").decimal("size"); });
    const auto error = check::error<ProtocolError>(read);
    check::contains(error.message, "row.size");
    check::that(!error.retryable, "a wrong type is final");
  }
}

TEST(anything_but_a_safe_integer_is_refused) {
  for (const auto* text :
       {"true", "-1", "9007199254740992", "\"1\"", "null", "1.0", "1e3", "18446744073709551616"}) {
    const auto row = decode_json(std::string(R"({"count":)") + text + "}");
    const auto read = decoded([&] { return Fields(row, "row").integer("count"); });
    check::contains(check::error<ProtocolError>(read).message, "row.count");
  }
  const auto row = decode_json(R"({"count":9007199254740991})");
  check::equal(Fields(row, "row").integer("count"), 9007199254740991);
}

TEST(a_missing_field_is_not_null) {
  const json null{{"mark", nullptr}};
  check::that(!Fields(null, "row").decimal_or_none("mark"), "null is none");
  const auto missing = json::object();
  const auto read = decoded([&] { return Fields(missing, "row").decimal_or_none("mark"); });
  check::equal(check::error<ProtocolError>(read).message, "row.mark is missing");
}

TEST(broken_json_is_an_error_that_can_be_tried_again) {
  for (const auto& body :
       {std::string("NaN"), std::string("{"), std::string(), std::string("\xff"),
        std::string(200'000, '['), std::string(200'000, '[') + std::string(200'000, ']')}) {
    const auto error = check::error<ProtocolError>(decoded([&] { return decode_json(body); }));
    check::that(error.retryable, "a cut body is retryable");
  }
  check::that(decode_json(R"(["[[\"[[", "\\"])").is_array(), "brackets inside a string");
}

TEST(a_window_holds_its_start_and_not_its_end) {
  constexpr flow::Window window{.from_ms = 1000, .to_ms = 2000};
  check::that(window.contains(1000) && window.contains(1999), "inside");
  check::that(!window.contains(999) && !window.contains(2000), "outside");
}

TEST(times_are_utc_milliseconds) {
  using namespace std::chrono;
  const auto moment = sys_days(2026y / December / 27) + 12h + 1'999us;
  check::equal(flow::to_ms(moment), 1798372800001);
  check::that(flow::from_ms(1798372800001) == sys_days(2026y / December / 27) + 12h + 1ms,
              "the way back");
  check::equal(flow::to_ms(sys_time<microseconds>(-1us)), -1);
}

} // namespace
