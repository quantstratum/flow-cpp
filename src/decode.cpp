#include "decode.hpp"

#include <format>

namespace flow::detail {
namespace {

/// Deeper than any answer. It keeps a hostile body from exhausting the stack.
constexpr int max_depth = 256;

bool too_deep(std::string_view body) {
  int depth = 0;
  bool quoted = false;
  for (std::size_t i = 0; i < body.size(); ++i) {
    const char c = body[i];
    if (quoted) {
      i += c == '\\' ? 1 : 0;
      quoted = c != '"';
    } else if (c == '"') {
      quoted = true;
    } else if (c == '[' || c == '{') {
      if (++depth > max_depth) {
        return true;
      }
    } else if (c == ']' || c == '}') {
      --depth;
    }
  }
  return false;
}

bool is_safe_integer(const nlohmann::json& value) {
  // A fraction, an exponent and a boolean are other types here.
  if (value.is_number_unsigned()) {
    return value.get<std::uint64_t>() <= static_cast<std::uint64_t>(max_integer);
  }
  return value.is_number_integer() && value.get<std::int64_t>() == 0;
}

} // namespace

nlohmann::json decode_json(std::string_view body) {
  if (!too_deep(body)) {
    auto value = nlohmann::json::parse(body, nullptr, false);
    if (!value.is_discarded()) {
      return value;
    }
  }
  throw DecodeFailure({.message = "the answer is not valid JSON", .retryable = true});
}

Fields::Fields(const nlohmann::json& value, std::string_view name, const Fields* parent,
               std::optional<std::size_t> index)
    : value_(&value), name_(name), parent_(parent), index_(index) {
  if (!value.is_object()) {
    throw DecodeFailure({.message = path() + " is not an object"});
  }
}

std::string Fields::path() const {
  auto text =
      parent_ == nullptr ? std::string(name_) : std::format("{}.{}", parent_->path(), name_);
  return index_ ? std::format("{}.{}", text, *index_) : text;
}

void Fields::fail(std::string_view name, std::string_view why) const {
  throw DecodeFailure({.message = std::format("{}.{} is {}", path(), name, why)});
}

const nlohmann::json& Fields::get(std::string_view name) const {
  const auto found = value_->find(name);
  if (found == value_->end()) {
    fail(name, "missing");
  }
  return *found;
}

const nlohmann::json& Fields::list(std::string_view name) const {
  const auto& value = get(name);
  if (!value.is_array()) {
    fail(name, "not a list");
  }
  return value;
}

std::string Fields::text(std::string_view name) const {
  const auto& value = get(name);
  if (!value.is_string()) {
    fail(name, "not a string");
  }
  return value.get<std::string>();
}

bool Fields::boolean(std::string_view name) const {
  const auto& value = get(name);
  if (!value.is_boolean()) {
    fail(name, "not a boolean");
  }
  return value.get<bool>();
}

std::int64_t Fields::integer(std::string_view name) const {
  const auto& value = get(name);
  if (!is_safe_integer(value)) {
    fail(name, "not an integer from 0 to 2^53 - 1");
  }
  return value.get<std::int64_t>();
}

Decimal Fields::decimal(std::string_view name) const {
  const auto& value = get(name);
  const auto number =
      value.is_string() ? Decimal::parse(value.get_ref<const std::string&>()) : std::nullopt;
  if (!number) {
    fail(name, "not a decimal string of at most 38 digits");
  }
  return *number;
}

std::optional<std::string> Fields::text_or_none(std::string_view name) const {
  return get(name).is_null() ? std::nullopt : std::optional(text(name));
}

std::optional<std::int64_t> Fields::integer_or_none(std::string_view name) const {
  return get(name).is_null() ? std::nullopt : std::optional(integer(name));
}

std::optional<Decimal> Fields::decimal_or_none(std::string_view name) const {
  return get(name).is_null() ? std::nullopt : std::optional(decimal(name));
}

Fields Fields::child(std::string_view name) const {
  return {get(name), name, this};
}

bool Fields::is_null(std::string_view name) const {
  return get(name).is_null();
}

std::map<std::string, std::string> Fields::text_map(std::string_view name) const {
  const auto fields = child(name);
  std::map<std::string, std::string> result;
  for (const auto& item : fields.value_->items()) {
    result.emplace(item.key(), fields.text(item.key()));
  }
  return result;
}

std::map<std::string, Detail> Fields::details(std::string_view name) const {
  const auto fields = child(name);
  std::map<std::string, Detail> result;
  for (const auto& item : fields.value_->items()) {
    const auto& value = item.value();
    if (value.is_string()) {
      result.emplace(item.key(), value.get<std::string>());
    } else if (is_safe_integer(value)) {
      result.emplace(item.key(), value.get<std::int64_t>());
    } else {
      result.emplace(item.key(), JsonText{value.dump()});
    }
  }
  return result;
}

} // namespace flow::detail
