#pragma once

#include "flow/decimal.hpp"
#include "flow/error.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/// Strict reading of JSON. Unknown fields are ignored; a missing or wrong one is an error.
namespace flow::detail {

inline constexpr std::int64_t max_integer = 9'007'199'254'740'991; // 2^53 - 1

/// Only inside the library: `decoded` turns it into a ProtocolError.
class DecodeFailure : public std::exception {
public:
  explicit DecodeFailure(ProtocolError error) : error_(std::move(error)) {}
  [[nodiscard]] const char* what() const noexcept override {
    return error_.message.c_str();
  }
  [[nodiscard]] const ProtocolError& error() const {
    return error_;
  }

private:
  ProtocolError error_;
};

template <class Read> auto decoded(Read read) -> Result<decltype(read())> {
  try {
    return read();
  } catch (const DecodeFailure& failure) {
    return std::unexpected(failure.error());
  }
}

/// An error of this function is retryable: the body was cut.
nlohmann::json decode_json(std::string_view body);

/// The fields of one JSON object. It must not outlive the one that it comes from.
class Fields {
public:
  Fields(const nlohmann::json& value, std::string_view name, const Fields* parent = nullptr,
         std::optional<std::size_t> index = std::nullopt);

  [[nodiscard]] std::string text(std::string_view name) const;
  [[nodiscard]] std::optional<std::string> text_or_none(std::string_view name) const;
  [[nodiscard]] bool boolean(std::string_view name) const;
  [[nodiscard]] std::int64_t integer(std::string_view name) const;
  [[nodiscard]] std::optional<std::int64_t> integer_or_none(std::string_view name) const;
  [[nodiscard]] Decimal decimal(std::string_view name) const;
  [[nodiscard]] std::optional<Decimal> decimal_or_none(std::string_view name) const;
  [[nodiscard]] Fields child(std::string_view name) const;
  [[nodiscard]] bool is_null(std::string_view name) const;
  [[nodiscard]] std::map<std::string, std::string> text_map(std::string_view name) const;
  [[nodiscard]] std::map<std::string, Detail> details(std::string_view name) const;

  template <class T> [[nodiscard]] std::vector<T> rows(std::string_view name) const;
  /// None when the field is not there. Null is still an error.
  template <class T>
  [[nodiscard]] std::optional<std::vector<T>> rows_if_there(std::string_view name) const {
    return value_->contains(name) ? std::optional(rows<T>(name)) : std::nullopt;
  }

private:
  [[nodiscard]] const nlohmann::json& get(std::string_view name) const;
  [[nodiscard]] const nlohmann::json& list(std::string_view name) const;
  [[nodiscard]] std::string path() const;
  [[noreturn]] void fail(std::string_view name, std::string_view why) const;

  const nlohmann::json* value_;
  std::string_view name_;
  const Fields* parent_;
  std::optional<std::size_t> index_;
};

/// Defined in models.cpp for each shape of the contract.
template <class T> T read(const Fields& f);

template <class T> std::vector<T> Fields::rows(std::string_view name) const {
  const auto& values = list(name);
  std::vector<T> result;
  result.reserve(values.size());
  for (std::size_t i = 0; i < values.size(); ++i) {
    result.push_back(read<T>(Fields(values[i], name, this, i)));
  }
  return result;
}

} // namespace flow::detail
