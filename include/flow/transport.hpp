#pragma once

#include "flow/error.hpp"

#include <chrono>
#include <cstddef>
#include <iosfwd>
#include <map>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

namespace flow {

/// A key. Its printed form is always redacted.
class ApiKey {
public:
  /// Refuses anything but visible ASCII without spaces.
  [[nodiscard]] static Result<ApiKey> create(std::string secret);

  /// The value of the Authorization header.
  [[nodiscard]] std::string header() const {
    return "Bearer " + secret_;
  }

  friend std::ostream& operator<<(std::ostream& out, const ApiKey& key);

private:
  explicit ApiKey(std::string secret) : secret_(std::move(secret)) {}
  std::string secret_;
};

/// Headers by name, without regard to case.
class Headers {
public:
  void add(std::string_view name, std::string_view value);
  [[nodiscard]] std::optional<std::string> get(std::string_view name) const;

private:
  std::map<std::string, std::string> values_;
};

/// A GET. The key goes only in the Authorization header.
struct HttpRequest {
  std::string url;
  ApiKey key;
  std::chrono::steady_clock::time_point deadline;
  std::size_t max_body_bytes;
};

struct HttpResponse {
  int status = 0;
  Headers headers;
  std::string body;
};

/// Sends one request, without retries and without following a redirect. Replace it in a test.
/// It can be called from several threads at once.
class Transport {
public:
  Transport() = default;
  Transport(const Transport&) = delete;
  Transport& operator=(const Transport&) = delete;
  Transport(Transport&&) = delete;
  Transport& operator=(Transport&&) = delete;
  virtual ~Transport() = default;

  virtual Result<HttpResponse> get(const HttpRequest& request, const std::stop_token& stop) = 0;
};

} // namespace flow
