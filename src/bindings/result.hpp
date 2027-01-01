#pragma once

#include "arrays.hpp"

#include <pyatl/live.hpp>

#include <nanobind/nanobind.h>
#include <nanobind/stl/optional.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>

#include <utility>

namespace pyatl {

/** The result as `TradeResult`'s fields; None where no market was read. */
inline nb::dict to_dict(TradeResult r) {
  nb::dict d;
  d["ending"] = r.ending;
  d["refused"] = r.refused;
  d["fills"] = d["orders"] = d["positions"] = nb::none();
  d["currency"] = r.currency;
  d["cash"] = nb::cast(r.cash);
  if (r.market_read) {
    nb::dict fills;
    fills["time"] = array(std::move(r.fill_time));
    fills["symbol"] = nb::cast(r.fill_symbol);
    fills["side"] = nb::cast(r.fill_side);
    fills["order_id"] = nb::cast(r.fill_order_id);
    fills["quantity"] = array(std::move(r.fill_quantity));
    fills["price"] = array(std::move(r.fill_price));
    fills["commission"] = array(std::move(r.fill_commission));
    fills["tax"] = array(std::move(r.fill_tax));
    d["fills"] = fills;
    nb::dict orders;
    orders["time"] = array(std::move(r.order_time));
    orders["symbol"] = nb::cast(r.order_symbol);
    orders["side"] = nb::cast(r.order_side);
    orders["order_id"] = nb::cast(r.order_id);
    orders["quantity"] = array(std::move(r.order_quantity));
    orders["status"] = nb::cast(r.order_status);
    d["orders"] = orders;
    nb::dict positions;
    for (const auto& [symbol, quantity] : r.positions) {
      positions[symbol.c_str()] = quantity;
    }
    d["positions"] = positions;
  }
  nb::list open;
  for (const auto& order : r.open_orders) {
    nb::dict row;
    row["symbol"] = order.symbol;
    row["side"] = order.side;
    row["order_id"] = order.order_id;
    row["quantity"] = to_double(order.quantity);
    row["limit"] = order.limit ? nb::cast(to_double(*order.limit)) : nb::none();
    open.append(row);
  }
  d["open_orders"] = open;
  return d;
}

} // namespace pyatl
