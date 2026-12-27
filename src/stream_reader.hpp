#pragma once

#include "decode.hpp"
#include "flow/stream.hpp"
#include "http.hpp"
#include "websocket.hpp"

#include <chrono>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace flow::detail {

/// Keeps the order of each stream, and connects again.
class StreamReader {
public:
  using Clock = std::chrono::steady_clock;
  using Output = std::optional<Result<StreamMessage>>;

  /// Without any frame for this time the connection is lost.
  static constexpr std::chrono::milliseconds usual_silence{45'000};

  StreamReader(std::shared_ptr<const Http> http, std::vector<Subscription> subscriptions,
               std::stop_token stop, std::chrono::milliseconds silence = usual_silence);

  Output next();

private:
  enum class State : std::uint8_t { waiting, live, resuming, refused };
  enum class Ask : std::uint8_t { nothing, subscribe, resume };

  struct Follow {
    Subscription subscription;
    std::string name{};
    State state = State::waiting;
    std::string epoch{};
    std::int64_t applied = 0;
    /// A Disconnected was given and nothing after it.
    bool lost = false;
    /// What to send, and when.
    Ask ask = Ask::nothing;
    Clock::time_point ask_at{};
    /// The id of the last request, which its answer has.
    std::string request{};
    int failures = 0;
  };

  Output finish(Error error);
  Output lose(Error error, std::optional<std::chrono::milliseconds> wait = std::nullopt);
  Output closed(const Frame& frame);
  Output connect();
  Result<void> open_first();
  void ask_for_all();
  Result<void> send_asks();
  [[nodiscard]] bool all_refused() const;
  /// When the next read must end.
  [[nodiscard]] Clock::time_point next_ask(Clock::time_point until) const;

  std::optional<StreamMessage> handle(std::string_view text);
  std::optional<StreamMessage> on_error(const Fields& f);
  std::optional<StreamMessage> on_snapshot(const Fields& f, Follow& follow);
  std::optional<StreamMessage> on_update(const Fields& f, Follow& follow);
  std::optional<StreamMessage> on_gap(const Fields& f, Follow& follow);
  std::optional<StreamMessage> on_resumed(const Fields& f, Follow& follow);
  /// True when the message with this sequence is the next one. After a later one it asks to resume.
  static bool take(Follow& follow, const std::string& epoch, std::int64_t sequence);
  void is_good(Follow& follow);

  std::shared_ptr<const Http> http_;
  std::stop_token stop_;
  std::chrono::milliseconds silence_;
  std::optional<Error> wrong_;
  std::vector<Follow> follows_;
  std::unique_ptr<WebSocket> socket_;
  bool opened_ = false;
  bool ended_ = false;
  bool can_send_ = true;
  std::int64_t last_id_ = 0;
  /// The connections in a row that were lost before they lasted.
  int failures_ = 0;
  /// When this connection gave its first snapshot or resumed.
  std::optional<Clock::time_point> good_since_;
  Clock::time_point retry_at_;
  std::optional<std::int64_t> last_delay_ms_;
};

} // namespace flow::detail
