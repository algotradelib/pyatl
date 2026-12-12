// pyatl._live: a run on the mock broker.
#include "arrays.hpp"

#include <pyatl/live.hpp>

#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>

namespace nb = nanobind;
using namespace nb::literals;

namespace pyatl {
namespace {

nb::dict to_dict(TradeResult r) {
  nb::dict fills;
  fills["time"] = array(std::move(r.fill_time));
  fills["symbol"] = nb::cast(r.fill_symbol);
  fills["side"] = nb::cast(r.fill_side);
  fills["order_id"] = nb::cast(r.fill_order_id);
  fills["quantity"] = array(std::move(r.fill_quantity));
  fills["price"] = array(std::move(r.fill_price));
  fills["commission"] = array(std::move(r.fill_commission));
  fills["tax"] = array(std::move(r.fill_tax));
  nb::dict orders;
  orders["time"] = array(std::move(r.order_time));
  orders["symbol"] = nb::cast(r.order_symbol);
  orders["side"] = nb::cast(r.order_side);
  orders["order_id"] = nb::cast(r.order_id);
  orders["quantity"] = array(std::move(r.order_quantity));
  orders["status"] = nb::cast(r.order_status);
  nb::dict positions;
  for (const auto& [symbol, quantity] : r.positions) {
    positions[symbol.c_str()] = quantity;
  }
  nb::dict d;
  d["ending"] = r.ending;
  d["fills"] = fills;
  d["orders"] = orders;
  d["refused"] = r.refused;
  d["cash"] = r.cash;
  d["positions"] = positions;
  return d;
}

} // namespace
} // namespace pyatl

NB_MODULE(_live, m) {
  m.doc() = "algotradelib's live run, driven by a Python strategy; it takes _core's types";
  m.def(
    "trade",
    [](
      nb::handle strategy, const std::vector<pyatl::Series>& series, const pyatl::Settings& settings, int warmup,
      const std::string& journal
    ) {
      return pyatl::to_dict(pyatl::trade(strategy, series, settings, warmup, journal));
    },
    "strategy"_a, "series"_a, "settings"_a, "warmup"_a, "journal"_a
  );
}
