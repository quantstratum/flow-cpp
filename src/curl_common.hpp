#pragma once

#include "flow/transport.hpp"

#include <csignal>
#include <curl/curl.h>
#include <memory>

/// What a request and the opening of a stream share.
namespace flow::detail {

template <auto free> struct Free {
  void operator()(auto* handle) const {
    free(handle);
  }
};
using HeaderList = std::unique_ptr<curl_slist, Free<curl_slist_free_all>>;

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
  Session();
  std::unique_ptr<CURLM, Free<curl_multi_cleanup>> multi;
  std::unique_ptr<CURL, Free<curl_easy_cleanup>> easy;
};

struct Received {
  HttpResponse response;
  std::size_t max_body_bytes = 0;
  bool too_large = false;
};

std::unexpected<Error> failed(CURLcode code);

/// None when there is no memory.
HeaderList request_headers(const ApiKey& key);

/// The options of every request: the address, the headers, no redirect and no proxy on loopback.
CURLcode set_common(CURL* easy, const HttpRequest& request, curl_slist* headers,
                    Received& received);

/// Drives the attached handle until its transfer ends, and gives the result of it.
Result<CURLcode> run(CURLM* multi, std::chrono::steady_clock::time_point deadline,
                     const std::stop_token& stop);

} // namespace flow::detail
