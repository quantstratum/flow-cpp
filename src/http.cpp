#include "http.hpp"

#include "decode.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <condition_variable>
#include <curl/curl.h>
#include <format>
#include <mutex>
#include <ostream>
#include <random>

namespace flow {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

/// Keeps the sums of time far from an overflow.
constexpr milliseconds longest = std::chrono::hours(24 * 365);

bool all_digits(std::string_view text) {
  return std::ranges::all_of(text, [](char c) { return c >= '0' && c <= '9'; });
}

std::optional<std::int64_t> digits(std::string_view text, std::size_t most) {
  if (text.empty() || text.size() > most || !all_digits(text)) {
    return std::nullopt;
  }
  std::int64_t value = 0;
  std::from_chars(text.data(), text.data() + text.size(), value);
  return value;
}

std::optional<std::int64_t> retry_after_ms(const Headers& headers) {
  const auto text = headers.get("Retry-After");
  if (!text) {
    return std::nullopt;
  }
  if (const auto seconds = digits(*text, 9)) {
    return *seconds * 1000;
  }
  const auto moment = curl_getdate(text->c_str(), nullptr);
  if (moment < 0) {
    return std::nullopt;
  }
  const auto now = to_ms(std::chrono::system_clock::now());
  return std::max<std::int64_t>(0, (static_cast<std::int64_t>(moment) * 1000) - now);
}

Limits read_limits(const Headers& headers) {
  const auto number = [&headers](std::string_view name) {
    return digits(headers.get(name).value_or(""), 16);
  };
  return {
      .rate_limit = number("X-RateLimit-Limit"),
      .rate_remaining = number("X-RateLimit-Remaining"),
      .rate_reset_s = number("X-RateLimit-Reset"),
      .quota_limit = number("X-Quota-Limit"),
      .quota_remaining = number("X-Quota-Remaining"),
      .quota_reset_ms = number("X-Quota-Reset-Ms"),
  };
}

} // namespace

namespace detail {

ApiError read_error(const Fields& f) {
  return {
      .status = 0,
      .code = f.text("code"),
      .message = f.text("message"),
      .retryable = f.boolean("retryable"),
      .retry_after_ms = f.integer_or_none("retry_after_ms"),
      .details = f.details("details"),
      .request_id = std::nullopt,
      .limits = {},
  };
}

ApiError api_error(const HttpResponse& response) {
  const auto header_ms = retry_after_ms(response.headers);
  auto error = decoded([&] {
    const auto body = decode_json(response.body);
    const Fields answer(body, "answer");
    auto result = read_error(answer.child("error"));
    result.status = response.status;
    result.retry_after_ms = result.retry_after_ms ? result.retry_after_ms : header_ms;
    result.request_id = answer.text("request_id");
    result.limits = read_limits(response.headers);
    return result;
  });
  if (error) {
    return *std::move(error);
  }
  constexpr std::array retryable{429, 502, 503, 504};
  return {
      .status = response.status,
      .code = std::nullopt,
      .message = "the answer is not an error of Flow",
      .retryable = std::ranges::contains(retryable, response.status),
      .retry_after_ms = header_ms,
      .details = {},
      .request_id = response.headers.get("X-Request-Id"),
      .limits = read_limits(response.headers),
  };
}

milliseconds limited(std::int64_t delay_ms) {
  return std::min(milliseconds(delay_ms), longest);
}

std::optional<std::string> wrong_text(std::string_view name, std::string_view value,
                                      std::int64_t most) {
  // The bytes 10xxxxxx continue a character.
  const auto length = std::ranges::count_if(
      value, [](char c) { return (static_cast<unsigned char>(c) & 0xC0U) != 0x80U; });
  if (length >= 1 && length <= most) {
    return std::nullopt;
  }
  return std::format("{} must have from 1 to {} characters", name, most);
}

bool can_retry(const Error& error) {
  if (const auto* api = std::get_if<ApiError>(&error)) {
    return api->retryable;
  }
  if (const auto* protocol = std::get_if<ProtocolError>(&error)) {
    return protocol->retryable;
  }
  return std::holds_alternative<TransportError>(error);
}

milliseconds next_wait(const Error& error, const RetryPolicy& retry, int attempt) {
  if (const auto* api = std::get_if<ApiError>(&error); api != nullptr && api->retry_after_ms) {
    return limited(*api->retry_after_ms);
  }
  thread_local std::mt19937_64 random{std::random_device{}()};
  const auto base = static_cast<double>(retry.base.count());
  const auto cap = static_cast<double>(retry.cap.count());
  std::uniform_real_distribution<double> wait(std::min(base, cap),
                                              std::min(cap, std::ldexp(base, attempt)));
  return milliseconds(std::llround(wait(random)));
}

bool wait_for(milliseconds wait, const std::stop_token& stop) {
  std::mutex mutex;
  std::condition_variable_any never;
  std::unique_lock lock(mutex);
  never.wait_for(lock, stop, wait, [] { return false; });
  return !stop.stop_requested();
}

} // namespace detail

namespace {

struct FreeUrl {
  void operator()(CURLU* url) const {
    curl_url_cleanup(url);
  }
  void operator()(char* text) const {
    curl_free(text);
  }
};

std::unexpected<Error> refused(std::string message) {
  return std::unexpected<Error>(InvalidArgument{std::move(message)});
}

/// The address in its normal form and without a slash at the end.
Result<std::string> check_base_url(const std::string& text) {
  const std::unique_ptr<CURLU, FreeUrl> url(curl_url());
  if (url == nullptr || curl_url_set(url.get(), CURLUPART_URL, text.c_str(), 0) != CURLUE_OK) {
    return refused("the base address must be a valid https address");
  }
  const auto part = [&url](CURLUPart name) {
    char* value = nullptr;
    const auto code = curl_url_get(url.get(), name, &value, 0);
    const std::unique_ptr<char, FreeUrl> owner(value);
    return code == CURLUE_OK ? std::optional<std::string>(value) : std::nullopt;
  };
  const auto host = part(CURLUPART_HOST);
  constexpr std::array<std::string_view, 3> loopback{"localhost", "127.0.0.1", "[::1]"};
  const auto scheme = part(CURLUPART_SCHEME);
  if (scheme != "https" &&
      (scheme != "http" || !std::ranges::contains(loopback, std::string_view(host.value_or(""))))) {
    return refused("the base address must use https");
  }
  if (part(CURLUPART_USER) || part(CURLUPART_PASSWORD) || text.find_first_of("?#") != text.npos) {
    return refused("the base address must have no user, query or fragment");
  }
  auto normal = part(CURLUPART_URL).value_or("");
  normal.resize(normal.find_last_not_of('/') + 1);
  return normal;
}

template <class... Cases> struct Overloaded : Cases... {
  using Cases::operator()...;
};

} // namespace

std::string to_string(const Error& error) {
  return std::visit(
      Overloaded{
          [](const ApiError& e) {
            const auto code = e.code.value_or("without a code");
            return e.status == 0 ? std::format("{}: {}", code, e.message)
                                 : std::format("{} {}: {}", e.status, code, e.message);
          },
          [](const ProtocolError& e) { return e.message; },
          [](const TransportError& e) { return e.message; },
          [](const DeadlineExceeded&) { return std::string("no answer within the deadline"); },
          [](const Cancelled&) { return std::string("the call was cancelled"); },
          [](const InvalidArgument& e) { return e.message; },
          [](const StreamClosed& e) {
            return std::format("the server closed the stream with {}{}{}", e.code,
                               e.reason.empty() ? "" : ": ", e.reason);
          },
      },
      error);
}

Result<ApiKey> ApiKey::create(std::string secret) {
  if (secret.empty() || !std::ranges::all_of(secret, [](char c) { return c > ' ' && c <= '~'; })) {
    return refused("the key must be visible ASCII without spaces");
  }
  return ApiKey(std::move(secret));
}

std::ostream& operator<<(std::ostream& out, const ApiKey& /*key*/) {
  return out << "ApiKey(redacted)";
}

namespace {

std::string lower(std::string_view text) {
  std::string result(text);
  std::ranges::transform(result, result.begin(), [](char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
  });
  return result;
}

} // namespace

void Headers::add(std::string_view name, std::string_view value) {
  constexpr std::string_view space = " \t\r\n";
  value.remove_prefix(std::min(value.find_first_not_of(space), value.size()));
  value = value.substr(0, value.find_last_not_of(space) + 1);
  const auto [found, added] = values_.try_emplace(lower(name), value);
  if (!added) {
    found->second.append(", ").append(value);
  }
}

std::optional<std::string> Headers::get(std::string_view name) const {
  const auto found = values_.find(lower(name));
  return found == values_.end() ? std::nullopt : std::optional(found->second);
}

namespace detail {

std::string percent_encode(std::string_view text) {
  std::string result;
  for (const char c : text) {
    const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                       std::string_view("-._~").contains(c);
    if (plain) {
      result += c;
    } else {
      result += std::format("%{:02X}", static_cast<unsigned char>(c));
    }
  }
  return result;
}

Result<std::shared_ptr<const Http>> Http::create(ApiKey key, ClientOptions options) {
  auto base = check_base_url(options.base_url);
  if (!base) {
    return std::unexpected(base.error());
  }
  options.base_url = *std::move(base);
  const auto& retry = options.retry;
  if (retry.attempts < 1 || retry.base < milliseconds::zero() || retry.cap < milliseconds::zero()) {
    return refused("a retry policy needs one attempt or more and waits of zero or more");
  }
  if (options.deadline <= milliseconds::zero() || options.max_body_bytes == 0) {
    return refused("the deadline and the size limit must be positive");
  }
  options.deadline = std::min(options.deadline, longest);
  if (options.transport == nullptr) {
    options.transport = make_curl_transport();
  }
  return std::shared_ptr<const Http>(new Http(std::move(key), std::move(options)));
}

Result<Answer> Http::get(std::string_view path, const Query& query,
                         const std::stop_token& stop) const {
  HttpRequest request{.url = options_.base_url + std::string(path),
                      .key = key_,
                      .deadline = Clock::now() + options_.deadline,
                      .max_body_bytes = options_.max_body_bytes};
  char separator = '?';
  for (const auto& [name, value] : query) {
    request.url += std::format("{}{}={}", separator, name, percent_encode(value));
    separator = '&';
  }
  for (int attempt = 1;; ++attempt) {
    if (stop.stop_requested()) {
      return std::unexpected(Cancelled{});
    }
    auto answer = once(request, stop);
    if (answer || !can_retry(answer.error()) || attempt >= options_.retry.attempts) {
      return answer;
    }
    const auto wait = next_wait(answer.error(), options_.retry, attempt);
    // The caller learns the real reason now instead of a deadline later.
    if (wait >= std::chrono::floor<milliseconds>(request.deadline - Clock::now())) {
      return answer;
    }
    if (!wait_for(wait, stop)) {
      return std::unexpected(Cancelled{});
    }
  }
}

HttpRequest Http::stream_request() const {
  // http becomes ws, and https becomes wss.
  return {.url = "ws" + options_.base_url.substr(std::string_view("http").size()) + "/stream",
          .key = key_,
          .deadline = Clock::now() + options_.deadline,
          .max_body_bytes = options_.max_body_bytes};
}

Result<Answer> Http::once(const HttpRequest& request, const std::stop_token& stop) const {
  auto response = options_.transport->get(request, stop);
  if (!response) {
    return std::unexpected(std::move(response).error());
  }
  if (response->body.size() > request.max_body_bytes) {
    return std::unexpected(ProtocolError{
        .message = std::format("the answer exceeds {} bytes", request.max_body_bytes)});
  }
  if (response->status != 200) {
    return std::unexpected(api_error(*response));
  }
  return decoded([&] {
    return Answer{.body = decode_json(response->body), .limits = read_limits(response->headers)};
  });
}

} // namespace detail
} // namespace flow
