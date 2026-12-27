#include "http.hpp"

#include <algorithm>
#include <csignal>
#include <curl/curl.h>
#include <format>
#include <mutex>

namespace flow::detail {
namespace {

using Clock = std::chrono::steady_clock;

template <auto free> struct Free {
  void operator()(auto* handle) const {
    free(handle);
  }
};

/// A write to a closed TLS connection can raise SIGPIPE, which would end the process of the caller.
/// This holds it back in this thread and takes the one that came.
class BlockSigpipe {
public:
  BlockSigpipe() {
    sigemptyset(&pipe_);
    sigaddset(&pipe_, SIGPIPE);
    if (!before_) {
      pthread_sigmask(SIG_BLOCK, &pipe_, &old_);
    }
  }
  ~BlockSigpipe() {
    if (before_) {
      return;
    }
    if (is_pending()) {
      int signal = 0;
      sigwait(&pipe_, &signal);
    }
    pthread_sigmask(SIG_SETMASK, &old_, nullptr);
  }
  BlockSigpipe(const BlockSigpipe&) = delete;
  BlockSigpipe& operator=(const BlockSigpipe&) = delete;
  BlockSigpipe(BlockSigpipe&&) = delete;
  BlockSigpipe& operator=(BlockSigpipe&&) = delete;

private:
  static bool is_pending() {
    sigset_t pending{};
    sigpending(&pending);
    return sigismember(&pending, SIGPIPE) == 1;
  }

  bool before_ = is_pending();
  sigset_t pipe_{};
  sigset_t old_{};
};

/// The handles of one request at a time. The multi handle keeps the open connections.
struct Session {
  std::unique_ptr<CURLM, Free<curl_multi_cleanup>> multi{curl_multi_init()};
  std::unique_ptr<CURL, Free<curl_easy_cleanup>> easy{curl_easy_init()};
};

struct Received {
  HttpResponse response;
  std::size_t max_body_bytes = 0;
  bool too_large = false;
};

std::size_t on_body(char* data, std::size_t size, std::size_t count, void* user) {
  auto& received = *static_cast<Received*>(user);
  const auto bytes = size * count;
  if (bytes > received.max_body_bytes - received.response.body.size()) {
    received.too_large = true;
    return CURL_WRITEFUNC_ERROR;
  }
  received.response.body.append(data, bytes);
  return bytes;
}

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

std::unexpected<Error> failed(CURLcode code) {
  return std::unexpected<Error>(
      TransportError{std::format("the request failed: {}", curl_easy_strerror(code))});
}

class CurlTransport final : public Transport {
public:
  CurlTransport() = default;
  CurlTransport(const CurlTransport&) = delete;
  CurlTransport& operator=(const CurlTransport&) = delete;
  CurlTransport(CurlTransport&&) = delete;
  CurlTransport& operator=(CurlTransport&&) = delete;
  ~CurlTransport() override {
    const BlockSigpipe block;
    idle_.clear();
  }

  Result<HttpResponse> get(const HttpRequest& request, const std::stop_token& stop) override {
    const BlockSigpipe block;
    auto session = take();
    if (session->multi == nullptr || session->easy == nullptr) {
      return failed(CURLE_FAILED_INIT);
    }
    auto result = perform(*session, request, stop);
    const std::scoped_lock lock(mutex_);
    idle_.push_back(std::move(session));
    return result;
  }

private:
  std::unique_ptr<Session> take() {
    const std::scoped_lock lock(mutex_);
    if (idle_.empty()) {
      return std::make_unique<Session>();
    }
    auto session = std::move(idle_.back());
    idle_.pop_back();
    return session;
  }

  static Result<HttpResponse> perform(Session& session, const HttpRequest& request,
                                      const std::stop_token& stop);

  std::mutex mutex_;
  std::vector<std::unique_ptr<Session>> idle_;
};

Result<HttpResponse> CurlTransport::perform(Session& session, const HttpRequest& request,
                                            const std::stop_token& stop) {
  auto* easy = session.easy.get();
  auto* multi = session.multi.get();
  Received received{.response = {}, .max_body_bytes = request.max_body_bytes};
  const std::unique_ptr<curl_slist, Free<curl_slist_free_all>> headers(
      curl_slist_append(nullptr, ("Authorization: " + request.key.header()).c_str()));
  if (headers == nullptr ||
      curl_slist_append(headers.get(), "Accept: application/json") == nullptr) {
    return failed(CURLE_OUT_OF_MEMORY);
  }
  // The client refuses http for any host but the loopback, where a proxy must not see the key.
  const bool plain = request.url.starts_with("http://");

  curl_easy_reset(easy);
  auto code = CURLE_OK;
  const auto set = [&](CURLoption option, auto value) {
    if (code == CURLE_OK) {
      code = curl_easy_setopt(easy, option, value);
    }
  };
  set(CURLOPT_URL, request.url.c_str());
  set(CURLOPT_PROTOCOLS_STR, plain ? "http" : "https");
  if (plain) {
    set(CURLOPT_NOPROXY, "*");
  }
  set(CURLOPT_FOLLOWLOCATION, 0L);
  set(CURLOPT_SSLVERSION, static_cast<long>(CURL_SSLVERSION_TLSv1_2));
  set(CURLOPT_HTTPHEADER, headers.get());
  set(CURLOPT_ACCEPT_ENCODING, "gzip");
  set(CURLOPT_NOSIGNAL, 1L);
  // Without it a cancelled call waits for the lookup of the name.
  set(CURLOPT_QUICK_EXIT, 1L);
  set(CURLOPT_WRITEFUNCTION, &on_body);
  set(CURLOPT_WRITEDATA, static_cast<void*>(&received));
  set(CURLOPT_HEADERFUNCTION, &on_header);
  set(CURLOPT_HEADERDATA, static_cast<void*>(&received));
  if (code != CURLE_OK) {
    return failed(code);
  }
  if (curl_multi_add_handle(multi, easy) != CURLM_OK) {
    return failed(CURLE_FAILED_INIT);
  }
  const auto detach = [multi](CURL* handle) { curl_multi_remove_handle(multi, handle); };
  const std::unique_ptr<CURL, decltype(detach)> attached(easy, detach);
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
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(request.deadline - Clock::now());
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
  code = done == nullptr ? CURLE_FAILED_INIT : done->data.result;
  if (received.too_large) {
    return std::unexpected(ProtocolError{
        .message = std::format("the answer exceeds {} bytes", request.max_body_bytes)});
  }
  if (code == CURLE_BAD_CONTENT_ENCODING) {
    return std::unexpected(ProtocolError{.message = "the answer has a broken content encoding"});
  }
  if (code != CURLE_OK) {
    return failed(code);
  }
  long status = 0;
  curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &status);
  received.response.status = static_cast<int>(status);
  return std::move(received.response);
}

} // namespace

std::shared_ptr<Transport> make_curl_transport() {
  static const auto global = curl_global_init(CURL_GLOBAL_DEFAULT);
  static_cast<void>(global);
  return std::make_shared<CurlTransport>();
}

} // namespace flow::detail
