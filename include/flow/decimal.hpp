#pragma once

#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace flow {

/// An exact decimal of at most 38 digits. It keeps its scale: "2999.10" prints "2999.10".
/// It compares by value, so 2999.10 equals 2999.1. There is no way in or out through a double.
class Decimal {
public:
  Decimal() = default;

  /// Reads the form of the contract: no exponent, no plus sign, no spaces, no extra zero in front.
  [[nodiscard]] static std::optional<Decimal> parse(std::string_view text);

  [[nodiscard]] std::string to_string() const;
  [[nodiscard]] unsigned scale() const {
    return scale_;
  }
  [[nodiscard]] bool is_negative() const {
    return negative_;
  }
  [[nodiscard]] bool is_zero() const {
    return high_ == 0 && low_ == 0;
  }

  friend std::weak_ordering operator<=>(const Decimal& a, const Decimal& b);
  friend bool operator==(const Decimal& a, const Decimal& b) {
    return (a <=> b) == 0;
  }

private:
  // The digits without the point are high_ * 10^19 + low_.
  std::uint64_t high_ = 0;
  std::uint64_t low_ = 0;
  std::uint8_t scale_ = 0;
  bool negative_ = false;
};

} // namespace flow
