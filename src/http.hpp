#pragma once

#include "decode.hpp"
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

/// The error of an answer that is not 200.
ApiError api_error(const HttpResponse& response);

/// The fields of the object `error`, which a stream has too.
ApiError read_error(const Fields& f);

bool can_retry(const Error& error);

/// The delay that the service asked for, or a random one that grows with the number of the attempt,
/// counted from 1.
std::chrono::milliseconds next_wait(const Error& error, const RetryPolicy& retry, int attempt);

/// A delay of the service, kept far from an overflow.
std::chrono::milliseconds limited(std::int64_t delay_ms);

/// Why a text argument is wrong, or none. The length is in characters.
std::optional<std::string> wrong_text(std::string_view name, std::string_view value,
                                      std::int64_t longest);

/// False when it was cancelled.
bool wait_for(std::chrono::milliseconds wait, const std::stop_token& stop);

/// GET requests to one base address, with one deadline over bounded retries.
class Http {
public:
  static Result<std::shared_ptr<const Http>> create(ApiKey key, ClientOptions options);

  [[nodiscard]] Result<Answer> get(std::string_view path, const Query& query,
                                   const std::stop_token& stop) const;

  /// The opening of the stream. Its deadline starts now.
  [[nodiscard]] HttpRequest stream_request() const;

  [[nodiscard]] const RetryPolicy& retry() const {
    return options_.retry;
  }

private:
  Http(ApiKey key, ClientOptions options) : key_(std::move(key)), options_(std::move(options)) {}

  [[nodiscard]] Result<Answer> once(const HttpRequest& request, const std::stop_token& stop) const;

  ApiKey key_;
  ClientOptions options_;
};

} // namespace flow::detail
