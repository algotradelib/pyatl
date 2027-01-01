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
  d["ending"] = r.ending_;
  d["refused"] = r.refused_;
  d["fills"] = d["orders"] = d["positions"] = nb::none();
  d["currency"] = r.currency_;
  d["cash"] = nb::cast(r.cash_);
  if (r.market_read_) {
    nb::dict fills;
    fills["time"] = array(std::move(r.fill_time_));
    fills["symbol"] = nb::cast(r.fill_symbol_);
    fills["side"] = nb::cast(r.fill_side_);
    fills["order_id"] = nb::cast(r.fill_order_id_);
    fills["quantity"] = array(std::move(r.fill_quantity_));
    fills["price"] = array(std::move(r.fill_price_));
    fills["commission"] = array(std::move(r.fill_commission_));
    fills["tax"] = array(std::move(r.fill_tax_));
    d["fills"] = fills;
    nb::dict orders;
    orders["time"] = array(std::move(r.order_time_));
    orders["symbol"] = nb::cast(r.order_symbol_);
    orders["side"] = nb::cast(r.order_side_);
    orders["order_id"] = nb::cast(r.order_id_);
    orders["quantity"] = array(std::move(r.order_quantity_));
    orders["status"] = nb::cast(r.order_status_);
    d["orders"] = orders;
    nb::dict positions;
    for (const auto& [symbol, quantity] : r.positions_) {
      positions[symbol.c_str()] = quantity;
    }
    d["positions"] = positions;
  }
  nb::list open;
  for (const auto& order : r.open_orders_) {
    nb::dict row;
    row["symbol"] = order.symbol_;
    row["side"] = order.side_;
    row["order_id"] = order.order_id_;
    row["quantity"] = to_double(order.quantity_);
    row["limit"] = order.limit_ ? nb::cast(to_double(*order.limit_)) : nb::none();
    open.append(row);
  }
  d["open_orders"] = open;
  return d;
}

} // namespace pyatl
