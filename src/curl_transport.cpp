#include "curl_common.hpp"
#include "http.hpp"

#include <format>
#include <mutex>

namespace flow::detail {
namespace {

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
  const auto headers = request_headers(request.key);
  if (headers == nullptr) {
    return failed(CURLE_OUT_OF_MEMORY);
  }
  curl_easy_reset(easy);
  if (const auto code = set_common(easy, request, headers.get(), received); code != CURLE_OK) {
    return failed(code);
  }
  curl_easy_setopt(easy, CURLOPT_ACCEPT_ENCODING, "gzip");
  curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, &on_body);
  curl_easy_setopt(easy, CURLOPT_WRITEDATA, static_cast<void*>(&received));
  if (curl_multi_add_handle(multi, easy) != CURLM_OK) {
    return failed(CURLE_FAILED_INIT);
  }
  const auto detach = [multi](CURL* handle) { curl_multi_remove_handle(multi, handle); };
  const std::unique_ptr<CURL, decltype(detach)> attached(easy, detach);
  const auto code = run(multi, request.deadline, stop);
  if (!code) {
    return std::unexpected(code.error());
  }
  if (received.too_large) {
    return std::unexpected(ProtocolError{
        .message = std::format("the answer exceeds {} bytes", request.max_body_bytes)});
  }
  if (*code == CURLE_BAD_CONTENT_ENCODING) {
    return std::unexpected(ProtocolError{.message = "the answer has a broken content encoding"});
  }
  if (*code != CURLE_OK) {
    return failed(*code);
  }
  long status = 0;
  curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &status);
  received.response.status = static_cast<int>(status);
  return std::move(received.response);
}

} // namespace

std::shared_ptr<Transport> make_curl_transport() {
  return std::make_shared<CurlTransport>();
}

} // namespace flow::detail
