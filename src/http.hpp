#pragma once

#include "flow/client.hpp"

#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

namespace flow::detail {

std::shared_ptr<Transport> make_curl_transport();

/// Everything but letters, digits and "-._~" as %XX.
std::string percent_encode(std::string_view text);

/// A correct answer, decoded but not read yet.
struct Answer {
  nlohmann::json body;
  Limits limits;
};

/// GET requests to one base address, with one deadline over bounded retries.
class Http {
public:
  static Result<std::shared_ptr<const Http>> create(ApiKey key, ClientOptions options);

  [[nodiscard]] Result<Answer> get(std::string_view path, const Query& query,
                                   const std::stop_token& stop) const;

private:
  Http(ApiKey key, ClientOptions options) : key_(std::move(key)), options_(std::move(options)) {}

  [[nodiscard]] Result<Answer> once(const HttpRequest& request, const std::stop_token& stop) const;

  ApiKey key_;
  ClientOptions options_;
};

} // namespace flow::detail
