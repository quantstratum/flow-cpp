#include "flow/decimal.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>

namespace flow {
namespace {

constexpr std::size_t max_digits = 38;
constexpr std::size_t half = max_digits / 2;
using Digits = std::array<char, max_digits>;

bool all_digits(std::string_view text) {
  return std::ranges::all_of(text, [](char c) { return c >= '0' && c <= '9'; });
}

std::uint64_t number(std::string_view digits) {
  std::uint64_t value = 0;
  std::from_chars(digits.data(), digits.data() + digits.size(), value);
  return value;
}

/// All 38 digits, with zeros in front.
Digits expand(std::uint64_t high, std::uint64_t low) {
  Digits digits{};
  for (std::size_t i = half; i-- > 0;) {
    digits.at(i) = static_cast<char>('0' + (high % 10));
    digits.at(half + i) = static_cast<char>('0' + (low % 10));
    high /= 10;
    low /= 10;
  }
  return digits;
}

std::strong_ordering compare_magnitude(std::string_view a, unsigned a_scale, std::string_view b,
                                       unsigned b_scale) {
  const auto whole = [](std::string_view digits, unsigned scale) {
    digits.remove_suffix(scale);
    digits.remove_prefix(std::min(digits.find_first_not_of('0'), digits.size()));
    return digits;
  };
  const auto fraction = [](std::string_view digits, unsigned scale) {
    digits.remove_prefix(digits.size() - scale);
    return digits.substr(0, digits.find_last_not_of('0') + 1);
  };
  const auto a_whole = whole(a, a_scale);
  const auto b_whole = whole(b, b_scale);
  if (const auto order = a_whole.size() <=> b_whole.size(); order != 0) {
    return order;
  }
  if (const auto order = a_whole <=> b_whole; order != 0) {
    return order;
  }
  return fraction(a, a_scale) <=> fraction(b, b_scale);
}

} // namespace

std::optional<Decimal> Decimal::parse(std::string_view text) {
  const bool negative = text.starts_with('-');
  text.remove_prefix(negative ? 1 : 0);
  const auto point = text.find('.');
  const auto whole = text.substr(0, point);
  const auto fraction = point == std::string_view::npos ? "" : text.substr(point + 1);
  if (whole.empty() || (whole.size() > 1 && whole.front() == '0') || !all_digits(whole) ||
      !all_digits(fraction) || (point != std::string_view::npos && fraction.empty()) ||
      whole.size() + fraction.size() > max_digits) {
    return std::nullopt;
  }
  Digits digits{};
  digits.fill('0');
  const auto rest = std::ranges::copy_backward(fraction, digits.end()).out;
  std::ranges::copy_backward(whole, rest);

  const std::string_view all(digits.data(), digits.size());
  Decimal result;
  result.high_ = number(all.substr(0, half));
  result.low_ = number(all.substr(half));
  result.scale_ = static_cast<std::uint8_t>(fraction.size());
  result.negative_ = negative && !result.is_zero();
  return result;
}

std::string Decimal::to_string() const {
  const auto digits = expand(high_, low_);
  const std::string_view all(digits.data(), digits.size());
  const auto point = max_digits - scale_;
  std::string text = negative_ ? "-" : "";
  text += all.substr(std::min(all.find_first_not_of('0'), point - 1), std::string_view::npos);
  if (scale_ > 0) {
    text.insert(text.size() - scale_, 1, '.');
  }
  return text;
}

std::weak_ordering operator<=>(const Decimal& a, const Decimal& b) {
  if (a.negative_ != b.negative_) {
    return a.negative_ ? std::weak_ordering::less : std::weak_ordering::greater;
  }
  const auto x = expand(a.high_, a.low_);
  const auto y = expand(b.high_, b.low_);
  const auto order =
      compare_magnitude({x.data(), x.size()}, a.scale_, {y.data(), y.size()}, b.scale_);
  return a.negative_ ? 0 <=> order : order;
}

} // namespace flow
