#pragma once

#include "arrays.hpp"

#include <pyatl/live.hpp>

#include <nanobind/nanobind.h>
#include <nanobind/stl/optional.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>

#include <utility>

namespace pyatl {

/** The result as `TradeResult`'s fields; None where the broker gave nothing. */
inline nb::dict to_dict(TradeResult r) {
  nb::dict d;
  d["ending"] = r.ending;
  d["fills"] = nb::none();
  if (r.fills_read) {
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
  }
  nb::dict orders;
  orders["time"] = array(std::move(r.order_time));
  orders["symbol"] = nb::cast(r.order_symbol);
  orders["side"] = nb::cast(r.order_side);
  orders["order_id"] = nb::cast(r.order_id);
  orders["quantity"] = array(std::move(r.order_quantity));
  orders["status"] = nb::cast(r.order_status);
  d["orders"] = orders;
  d["refused"] = r.refused;
  d["cash"] = nb::cast(r.cash);
  d["positions"] = nb::none();
  if (r.positions) {
    nb::dict positions;
    for (const auto& [symbol, quantity] : *r.positions) {
      positions[symbol.c_str()] = quantity;
    }
    d["positions"] = positions;
  }
  d["open_orders"] = nb::none();
  if (r.open_orders) {
    nb::list open;
    for (const auto& order : *r.open_orders) {
      nb::dict row;
      row["time"] = nb::cast(order.time);
      row["symbol"] = order.symbol;
      row["side"] = order.side;
      row["order_id"] = order.order_id;
      row["quantity"] = to_double(order.quantity);
      row["limit"] = order.limit ? nb::cast(to_double(*order.limit)) : nb::none();
      row["own"] = order.own;
      open.append(row);
    }
    d["open_orders"] = open;
  }
  nb::list unresolved;
  for (const auto& order : r.unresolved) {
    nb::dict row;
    row["journal_id"] = order.journal_id;
    row["symbol"] = order.symbol;
    row["side"] = order.side;
    row["quantity"] = to_double(order.quantity);
    unresolved.append(row);
  }
  d["unresolved"] = unresolved;
  return d;
}

} // namespace pyatl
