#include "flow/stream.hpp"

#include "stream_reader.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <set>

namespace flow {
namespace detail {
namespace {

using std::chrono::milliseconds;

/// After a close with 4429 when no error gave a delay.
constexpr milliseconds busy_wait{60'000};

std::optional<Error> check(const std::vector<Subscription>& subscriptions) {
  if (subscriptions.empty()) {
    return InvalidArgument{"a stream needs one subscription or more"};
  }
  std::set<std::pair<Channel, std::string_view>> seen;
  for (const auto& [channel, market] : subscriptions) {
    if (auto wrong = wrong_text("market", market, 64)) {
      return InvalidArgument{*std::move(wrong)};
    }
    if (!seen.emplace(channel, market).second) {
      return InvalidArgument{std::format("{}:{} is twice in the list", to_string(channel), market)};
    }
  }
  return std::nullopt;
}

template <class M> M with_trades(const Fields& f, const std::string& market) {
  return {.market = market,
          .epoch = f.text("epoch"),
          .sequence = f.integer("sequence"),
          .generated_ms = f.integer("generated_ms"),
          .trades = f.child("data").rows<Trade>("trades")};
}

template <class M> M with_book(const Fields& f, const std::string& market) {
  const auto data = f.child("data");
  return {.market = market,
          .epoch = f.text("epoch"),
          .sequence = f.integer("sequence"),
          .generated_ms = f.integer("generated_ms"),
          .book =
              data.is_null("book") ? std::nullopt : std::optional(read<Book>(data.child("book")))};
}

} // namespace

StreamReader::StreamReader(std::shared_ptr<const Http> http,
                           std::vector<Subscription> subscriptions, std::stop_token stop,
                           milliseconds silence)
    : http_(std::move(http)), stop_(std::move(stop)), silence_(silence),
      wrong_(check(subscriptions)) {
  for (auto& subscription : subscriptions) {
    auto name = std::format("{}:{}", to_string(subscription.channel), subscription.market);
    follows_.push_back({.subscription = std::move(subscription), .name = std::move(name)});
  }
}

StreamReader::Output StreamReader::next() {
  if (ended_) {
    return std::nullopt;
  }
  if (wrong_) {
    return finish(*wrong_);
  }
  // The time that the caller took does not count as silence.
  auto start = Clock::now();
  while (true) {
    if (stop_.stop_requested()) {
      return finish(Cancelled{});
    }
    if (socket_ == nullptr) {
      if (auto failure = connect()) {
        return failure;
      }
      start = Clock::now();
    }
    if (all_refused()) {
      ended_ = true;
      socket_.reset();
      return std::nullopt;
    }
    // After a failed send the frames that came before the close are still to be read.
    can_send_ = can_send_ && send_asks().has_value();
    const auto silent_at = std::max(start, socket_->last_arrival()) + silence_;
    const auto frame = socket_->receive(can_send_ ? next_ask(silent_at) : silent_at, stop_);
    if (!frame) {
      return can_retry(frame.error()) ? lose(frame.error()) : finish(frame.error());
    }
    if (!frame->has_value()) {
      if (Clock::now() >= std::max(start, socket_->last_arrival()) + silence_) {
        return lose(TransportError{std::format("no frame in {} ms", silence_.count())});
      }
      continue;
    }
    if ((*frame)->close) {
      return closed(**frame);
    }
    auto message = decoded([&] { return handle((*frame)->text); });
    if (!message) {
      return can_retry(message.error()) ? lose(message.error()) : finish(message.error());
    }
    if (*message) {
      return **std::move(message);
    }
  }
}

StreamReader::Output StreamReader::finish(Error error) {
  ended_ = true;
  socket_.reset();
  return std::unexpected(std::move(error));
}

StreamReader::Output StreamReader::lose(Error error, std::optional<milliseconds> wait) {
  if (std::holds_alternative<Cancelled>(error)) {
    return finish(std::move(error));
  }
  socket_.reset();
  for (auto& follow : follows_) {
    follow.lost = true;
  }
  // Each opening costs a request of the quota, so a short connection does not end the growth.
  if (good_since_ && Clock::now() - *good_since_ >= http_->retry().cap) {
    failures_ = 0;
  }
  good_since_.reset();
  ++failures_;
  const auto time = wait.value_or(next_wait(error, http_->retry(), failures_));
  retry_at_ = Clock::now() + time;
  return Disconnected{.error = std::move(error), .retry_in_ms = time.count()};
}

StreamReader::Output StreamReader::closed(const Frame& frame) {
  StreamClosed error{.code = frame.close.value_or(0), .reason = frame.text};
  if (error.code == 4400 || error.code == 4401) {
    return finish(std::move(error));
  }
  if (error.code == 4429) {
    return lose(std::move(error), last_delay_ms_ ? limited(*last_delay_ms_) : busy_wait);
  }
  return lose(std::move(error));
}

/// Nothing when the connection is open.
StreamReader::Output StreamReader::connect() {
  if (!opened_) {
    if (const auto first = open_first(); !first) {
      return finish(first.error());
    }
    opened_ = true;
  } else {
    const auto left = std::chrono::ceil<milliseconds>(retry_at_ - Clock::now());
    if (!wait_for(std::max(left, milliseconds(0)), stop_)) {
      return finish(Cancelled{});
    }
    auto socket = WebSocket::open(http_->stream_request(), stop_);
    if (!socket) {
      const auto& error = socket.error();
      const bool again = can_retry(error) || std::holds_alternative<DeadlineExceeded>(error);
      return again ? lose(error) : finish(error);
    }
    socket_ = *std::move(socket);
  }
  ask_for_all();
  return std::nullopt;
}

Result<void> StreamReader::open_first() {
  const auto request = http_->stream_request();
  for (int attempt = 1;; ++attempt) {
    auto socket = WebSocket::open(request, stop_);
    if (socket) {
      socket_ = *std::move(socket);
      return {};
    }
    const auto& error = socket.error();
    if (!can_retry(error) || attempt >= http_->retry().attempts) {
      return std::unexpected(error);
    }
    const auto wait = next_wait(error, http_->retry(), attempt);
    if (wait >= std::chrono::floor<milliseconds>(request.deadline - Clock::now())) {
      return std::unexpected(error);
    }
    if (!wait_for(wait, stop_)) {
      return std::unexpected(Cancelled{});
    }
  }
}

void StreamReader::ask_for_all() {
  can_send_ = true;
  last_id_ = 0;
  last_delay_ms_.reset();
  for (auto& follow : follows_) {
    follow.request.clear();
    if (follow.state == State::refused) {
      continue;
    }
    // The wait that the service asked for a subscription goes on in the new connection.
    if (follow.ask == Ask::subscribe && follow.ask_at > Clock::now()) {
      continue;
    }
    // A book has another epoch in each connection.
    const bool resume =
        follow.subscription.channel == Channel::trades && follow.state != State::waiting;
    follow.state = resume ? State::resuming : State::waiting;
    follow.ask = resume ? Ask::resume : Ask::subscribe;
    follow.ask_at = Clock::now();
  }
}

Result<void> StreamReader::send_asks() {
  for (auto& follow : follows_) {
    if (follow.ask == Ask::nothing || follow.ask_at > Clock::now()) {
      continue;
    }
    follow.request = std::to_string(++last_id_);
    nlohmann::json request{{"id", follow.request}};
    if (follow.ask == Ask::resume) {
      request["op"] = "resume";
      request["stream"] = follow.name;
      request["epoch"] = follow.epoch;
      request["after"] = follow.applied;
    } else {
      request["op"] = "subscribe";
      request["channel"] = to_string(follow.subscription.channel);
      request["market"] = follow.subscription.market;
    }
    follow.ask = Ask::nothing;
    // A market that is not UTF-8 is unknown to the service, and must not throw here.
    const auto text = request.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    if (auto sent = socket_->send(text, Clock::now() + silence_, stop_); !sent) {
      return sent;
    }
  }
  return {};
}

bool StreamReader::all_refused() const {
  return std::ranges::all_of(follows_, [](const auto& f) { return f.state == State::refused; });
}

StreamReader::Clock::time_point StreamReader::next_ask(Clock::time_point until) const {
  for (const auto& follow : follows_) {
    if (follow.ask != Ask::nothing) {
      until = std::min(until, follow.ask_at);
    }
  }
  return until;
}

std::optional<StreamMessage> StreamReader::handle(std::string_view text) {
  const auto json = decode_json(text);
  const Fields f(json, "message");
  const auto type = f.text("type");
  if (type == "error") {
    return on_error(f);
  }
  if (type == "heartbeat") {
    static_cast<void>(f.integer("generated_ms"));
    return std::nullopt;
  }
  if (type == "subscribed") {
    for (const auto* name : {"id", "stream", "epoch"}) {
      static_cast<void>(f.text(name));
    }
    return std::nullopt;
  }
  constexpr std::array<std::string_view, 4> known{"snapshot", "update", "gap", "resumed"};
  if (!std::ranges::contains(known, std::string_view(type))) {
    return std::nullopt;
  }
  const auto found = std::ranges::find(follows_, f.text("stream"), &Follow::name);
  if (found == follows_.end() || found->state == State::refused) {
    return std::nullopt;
  }
  if (type == "snapshot") {
    return on_snapshot(f, *found);
  }
  if (type == "update") {
    return on_update(f, *found);
  }
  return type == "gap" ? on_gap(f, *found) : on_resumed(f, *found);
}

std::optional<StreamMessage> StreamReader::on_error(const Fields& f) {
  const auto id = f.text_or_none("id");
  static_cast<void>(f.text_or_none("stream"));
  auto error = read_error(f.child("error"));
  last_delay_ms_ = error.retry_after_ms;
  const auto found = id ? std::ranges::find(follows_, *id, &Follow::request) : follows_.end();
  if (found == follows_.end() || found->state == State::refused) {
    return std::nullopt;
  }
  if (error.code == "resume_expired") {
    found->state = State::waiting;
    return std::nullopt;
  }
  if (error.retryable) {
    found->state = State::waiting;
    found->ask = Ask::subscribe;
    found->ask_at = Clock::now() + next_wait(error, http_->retry(), ++found->failures);
    return std::nullopt;
  }
  found->state = State::refused;
  found->ask = Ask::nothing;
  return Refused{.channel = found->subscription.channel,
                 .market = found->subscription.market,
                 .error = std::move(error)};
}

std::optional<StreamMessage> StreamReader::on_snapshot(const Fields& f, Follow& follow) {
  const auto& market = follow.subscription.market;
  StreamMessage message = follow.subscription.channel == Channel::trades
                              ? StreamMessage(with_trades<TradesSnapshot>(f, market))
                              : StreamMessage(with_book<BookSnapshot>(f, market));
  follow.epoch = f.text("epoch");
  follow.applied = f.integer("sequence");
  is_good(follow);
  return message;
}

std::optional<StreamMessage> StreamReader::on_update(const Fields& f, Follow& follow) {
  const auto& market = follow.subscription.market;
  StreamMessage message = follow.subscription.channel == Channel::trades
                              ? StreamMessage(with_trades<TradesUpdate>(f, market))
                              : StreamMessage(with_book<BookUpdate>(f, market));
  return take(follow, f.text("epoch"), f.integer("sequence")) ? std::optional(std::move(message))
                                                              : std::nullopt;
}

std::optional<StreamMessage> StreamReader::on_gap(const Fields& f, Follow& follow) {
  StreamGap gap{.channel = follow.subscription.channel,
                .market = follow.subscription.market,
                .from_ms = f.integer("from_ms"),
                .to_ms = f.integer_or_none("to_ms"),
                .reason = f.text("reason")};
  return take(follow, f.text("epoch"), f.integer("sequence"))
             ? std::optional<StreamMessage>(std::move(gap))
             : std::nullopt;
}

std::optional<StreamMessage> StreamReader::on_resumed(const Fields& f, Follow& follow) {
  const auto id = f.text("id");
  const auto epoch = f.text("epoch");
  static_cast<void>(f.integer("after"));
  if (follow.state != State::resuming || id != follow.request || epoch != follow.epoch) {
    return std::nullopt;
  }
  const bool lost = follow.lost;
  is_good(follow);
  if (!lost) {
    return std::nullopt;
  }
  return Resumed{.channel = follow.subscription.channel, .market = follow.subscription.market};
}

bool StreamReader::take(Follow& follow, const std::string& epoch, std::int64_t sequence) {
  if (follow.state != State::live || epoch != follow.epoch || sequence <= follow.applied) {
    return false;
  }
  if (sequence > follow.applied + 1) {
    follow.state = State::resuming;
    follow.ask = Ask::resume;
    follow.ask_at = Clock::now();
    return false;
  }
  follow.applied = sequence;
  return true;
}

void StreamReader::is_good(Follow& follow) {
  follow.state = State::live;
  follow.lost = false;
  follow.ask = Ask::nothing;
  follow.failures = 0;
  if (!good_since_) {
    good_since_ = Clock::now();
  }
}

} // namespace detail

std::string_view to_string(Channel channel) {
  return channel == Channel::trades ? "trades" : "book";
}

Stream::Stream(std::unique_ptr<detail::StreamReader> reader) : reader_(std::move(reader)) {}
Stream::Stream(Stream&& other) noexcept = default;
Stream& Stream::operator=(Stream&& other) noexcept = default;
Stream::~Stream() = default;

std::optional<Result<StreamMessage>> Stream::next() {
  return reader_->next();
}

} // namespace flow
