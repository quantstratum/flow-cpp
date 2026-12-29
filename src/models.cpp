#include "flow/models.hpp"

#include "decode.hpp"

namespace flow::detail {

template <> Meta read<Meta>(const Fields& f) {
  return {
      .request_id = f.text("request_id"),
      .generated_ms = f.integer("generated_ms"),
      .source = f.text("source"),
      .calculation = f.text_or_none("calculation"),
  };
}

template <> Window read<Window>(const Fields& f) {
  return {
      .from_ms = f.integer("from_ms"),
      .to_ms = f.integer("to_ms"),
  };
}

template <> Gap read<Gap>(const Fields& f) {
  return {
      .from_ms = f.integer("from_ms"),
      .to_ms = f.integer("to_ms"),
      .reason = f.text("reason"),
  };
}

template <> Unexamined read<Unexamined>(const Fields& f) {
  return {
      .kind = f.text("kind"),
      .from_ms = f.integer("from_ms"),
      .to_ms = f.integer("to_ms"),
      .reason = f.text("reason"),
  };
}

template <> Coverage read<Coverage>(const Fields& f) {
  return {
      .dataset = f.text("dataset"),
      .complete = f.boolean("complete"),
      .through_ms = f.integer_or_none("through_ms"),
      .gaps = f.rows<Gap>("gaps"),
      .not_examined = f.rows_if_there<Unexamined>("not_examined"),
  };
}

template <> Market read<Market>(const Fields& f) {
  return {
      .market = f.text("market"),
      .kind = f.text("kind"),
      .dex = f.text("dex"),
      .base = f.text("base"),
      .quote = f.text("quote"),
      .size_decimals = f.integer("size_decimals"),
      .delisted = f.boolean("delisted"),
  };
}

template <> Trade read<Trade>(const Fields& f) {
  return {
      .event_ms = f.integer("event_ms"),
      .received_ms = f.integer("received_ms"),
      .trade_id = f.integer("trade_id"),
      .side = f.text("side"),
      .price = f.decimal("price"),
      .size = f.decimal("size"),
  };
}

template <> Level read<Level>(const Fields& f) {
  return {
      .price = f.decimal("price"),
      .size = f.decimal("size"),
      .orders = f.integer_or_none("orders"),
  };
}

template <> Book read<Book>(const Fields& f) {
  return {
      .event_ms = f.integer("event_ms"),
      .received_ms = f.integer("received_ms"),
      .bids = f.rows<Level>("bids"),
      .asks = f.rows<Level>("asks"),
  };
}

template <> Context read<Context>(const Fields& f) {
  return {
      .received_ms = f.integer("received_ms"),
      .mark = f.decimal_or_none("mark"),
      .oracle = f.decimal_or_none("oracle"),
      .open_interest = f.decimal_or_none("open_interest"),
      .funding_hourly = f.decimal_or_none("funding_hourly"),
      .volume_24h = f.decimal_or_none("volume_24h"),
      .unavailable = f.text_map("unavailable"),
  };
}

template <> Candle read<Candle>(const Fields& f) {
  return {
      .open_ms = f.integer("open_ms"),
      .close_ms = f.integer("close_ms"),
      .open = f.decimal("open"),
      .high = f.decimal("high"),
      .low = f.decimal("low"),
      .close = f.decimal("close"),
      .volume = f.decimal("volume"),
      .volume_quote = f.decimal("volume_quote"),
      .trades = f.integer("trades"),
      .partial = f.boolean("partial"),
  };
}

template <> Funding read<Funding>(const Fields& f) {
  return {
      .event_ms = f.integer("event_ms"),
      .rate_hourly = f.decimal("rate_hourly"),
      .premium = f.decimal_or_none("premium"),
  };
}

template <> Event read<Event>(const Fields& f) {
  return {
      .id = f.text("id"),
      .market = f.text("market"),
      .kind = f.text("kind"),
      .rule = f.text("rule"),
      .state = f.text("state"),
      .start_ms = f.integer("start_ms"),
      .end_ms = f.integer("end_ms"),
      .known_ms = f.integer("known_ms"),
      .parameters = f.text_map("parameters"),
      .metrics = f.text_map("metrics"),
  };
}

} // namespace flow::detail
