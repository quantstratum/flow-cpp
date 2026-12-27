#include "curl_common.hpp"

#include <algorithm>
#include <format>

namespace flow::detail {
namespace {

using Clock = std::chrono::steady_clock;

std::size_t on_header(char* data, std::size_t size, std::size_t count, void* user) {
  auto& headers = static_cast<Received*>(user)->response.headers;
  const std::string_view line(data, size * count);
  if (line.starts_with("HTTP/")) {
    headers = {}; // An answer such as 100 can come before the real one.
  } else if (const auto colon = line.find(':'); colon != std::string_view::npos) {
    headers.add(line.substr(0, colon), line.substr(colon + 1));
  }
  return size * count;
}

} // namespace

Session::Session() {
  static const auto global = curl_global_init(CURL_GLOBAL_DEFAULT);
  static_cast<void>(global);
  multi.reset(curl_multi_init());
  easy.reset(curl_easy_init());
}

std::unexpected<Error> failed(CURLcode code) {
  return std::unexpected<Error>(
      TransportError{std::format("the request failed: {}", curl_easy_strerror(code))});
}

HeaderList request_headers(const ApiKey& key) {
  HeaderList headers(curl_slist_append(nullptr, ("Authorization: " + key.header()).c_str()));
  if (headers != nullptr &&
      curl_slist_append(headers.get(), "Accept: application/json") == nullptr) {
    headers.reset();
  }
  return headers;
}

CURLcode set_common(CURL* easy, const HttpRequest& request, curl_slist* headers,
                    Received& received) {
  auto code = CURLE_OK;
  const auto set = [&](CURLoption option, auto value) {
    if (code == CURLE_OK) {
      code = curl_easy_setopt(easy, option, value);
    }
  };
  // The client checked the scheme: only the loopback goes without TLS.
  const auto scheme = request.url.substr(0, request.url.find(':'));
  set(CURLOPT_URL, request.url.c_str());
  set(CURLOPT_PROTOCOLS_STR, scheme.c_str());
  if (!scheme.ends_with('s')) {
    set(CURLOPT_NOPROXY, "*"); // A proxy must not see the key.
  }
  set(CURLOPT_FOLLOWLOCATION, 0L);
  const long tls = CURL_SSLVERSION_TLSv1_2; // Not a long in every libcurl.
  set(CURLOPT_SSLVERSION, tls);
  set(CURLOPT_HTTPHEADER, headers);
  set(CURLOPT_NOSIGNAL, 1L);
  // Without it a cancelled call waits for the lookup of the name.
  set(CURLOPT_QUICK_EXIT, 1L);
  set(CURLOPT_HEADERFUNCTION, &on_header);
  set(CURLOPT_HEADERDATA, static_cast<void*>(&received));
  return code;
}

Result<CURLcode> run(CURLM* multi, Clock::time_point deadline, const std::stop_token& stop) {
  const std::stop_callback wake(stop, [multi] { curl_multi_wakeup(multi); });
  for (int running = 1;;) {
    if (curl_multi_perform(multi, &running) != CURLM_OK) {
      return failed(CURLE_FAILED_INIT);
    }
    if (running == 0) {
      break;
    }
    if (stop.stop_requested()) {
      return std::unexpected(Cancelled{});
    }
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
    if (left.count() <= 0) {
      return std::unexpected(DeadlineExceeded{});
    }
    const auto wait = static_cast<int>(std::min<std::int64_t>(left.count(), 1000));
    if (curl_multi_poll(multi, nullptr, 0, wait, nullptr) != CURLM_OK) {
      return failed(CURLE_FAILED_INIT);
    }
  }
  int queued = 0;
  const auto* done = curl_multi_info_read(multi, &queued);
  return done == nullptr ? CURLE_FAILED_INIT : done->data.result;
}

} // namespace flow::detail
