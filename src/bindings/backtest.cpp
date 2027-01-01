#include "arrays.hpp"
#include "bindings.hpp"

#include <pyatl/backtest.hpp>

#include <nanobind/stl/optional.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>

namespace nb = nanobind;
using namespace nb::literals;

namespace pyatl {
namespace {

using Indices = nb::ndarray<const std::int64_t, nb::ndim<1>, nb::c_contig, nb::device::cpu>;
using Times = nb::ndarray<const std::int64_t, nb::ndim<1>, nb::c_contig, nb::device::cpu>;
using Values = nb::ndarray<const double, nb::ndim<1>, nb::c_contig, nb::device::cpu>;

nb::dict to_dict(Result r) {
  nb::dict fills;
  fills["time"] = array(std::move(r.fill_time_));
  fills["symbol"] = nb::cast(r.fill_symbol_);
  fills["side"] = nb::cast(r.fill_side_);
  fills["order_id"] = nb::cast(r.fill_order_id_);
  fills["tag"] = nb::cast(r.fill_tag_);
  fills["quantity"] = array(std::move(r.fill_quantity_));
  fills["price"] = array(std::move(r.fill_price_));
  fills["commission"] = array(std::move(r.fill_commission_));
  fills["tax"] = array(std::move(r.fill_tax_));
  fills["slippage"] = array(std::move(r.fill_slippage_));
  nb::dict rejected;
  rejected["symbol"] = nb::cast(r.rejected_symbol_);
  rejected["reason"] = nb::cast(r.rejected_reason_);
  nb::dict refused;
  refused["symbol"] = nb::cast(r.refused_symbol_);
  refused["reason"] = nb::cast(r.refused_reason_);
  refused["limit"] = array(std::move(r.refused_limit_));
  refused["attempted"] = array(std::move(r.refused_attempted_));
  nb::dict equity;
  equity["time"] = array(std::move(r.equity_time_));
  equity["equity"] = array(std::move(r.equity_));
  equity["period_return"] = array(std::move(r.period_return_));
  nb::dict d;
  d["bars"] = r.bars_;
  d["fills"] = fills;
  d["equity"] = equity;
  d["opening_equity"] = r.opening_equity_;
  d["closing_equity"] = r.closing_equity_;
  d["halted"] = r.halted_;
  d["total_return"] = r.total_return_;
  d["sharpe"] = r.sharpe_;
  d["annualized_sharpe"] = r.annualized_sharpe_;
  d["max_drawdown"] = r.max_drawdown_;
  d["sortino"] = r.sortino_;
  d["turnover"] = r.turnover_;
  d["commission_paid"] = r.commission_paid_;
  d["tax_paid"] = r.tax_paid_;
  d["slippage_paid"] = r.slippage_paid_;
  d["rejected"] = rejected;
  d["refused"] = refused;
  d["unfilled"] = r.unfilled_;
  d["gaps"] = r.gaps_;
  d["unvalued_bars"] = r.unvalued_bars_;
  d["aborted"] = r.aborted_;
  d["overdrawn_bars"] = r.overdrawn_bars_;
  d["unchecked_fill_causality"] = r.unchecked_fill_causality_;
  d["lowest_cash"] = r.lowest_cash_;
  d["market_price_rule"] = r.market_price_rule_;
  d["market_fills_by_rule"] = r.market_fills_by_rule_;
  d["expired_day_orders"] = r.expired_day_orders_;
  d["multiple_instruments"] = r.multiple_instruments_;
  d["cost_totals_incomplete"] = r.cost_totals_incomplete_;
  d["volume_ignored"] = r.volume_ignored_;
  d["bar_tape_unverified"] = r.bar_tape_unverified_;
  d["sellable_is_whole_holding"] = r.sellable_is_whole_holding_;
  d["buying_power_is_ledger_cash"] = r.buying_power_is_ledger_cash_;
  d["periods_per_year"] = r.periods_per_year_;
  d["currency"] = r.currency_;
  return d;
}

void feed_bars(
  Replay& replay, Indices symbol, Times time, Values open, Values high, Values low, Values close, Values volume,
  int scale
) {
  const auto n = time.shape(0);
  if (symbol.shape(0) != n) {
    throw std::invalid_argument("symbol must have as many rows as time");
  }
  for (const auto* column : {&open, &high, &low, &close, &volume}) {
    if (column->shape(0) != n) {
      throw std::invalid_argument("every column must have as many rows as time");
    }
  }
  const auto s = checked_scale(scale);
  const auto count = static_cast<std::int64_t>(replay.symbol_count());
  Block block;
  block.symbol_.reserve(n);
  block.bars_.reserve(n);
  block.ends_.reserve(n);
  for (std::size_t i = 0; i < n; ++i) {
    if (symbol(i) < 0 || symbol(i) >= count) {
      throw std::invalid_argument(
        "symbol index " + std::to_string(symbol(i)) + " at row " + std::to_string(i) + " is not one of the replay's " +
        std::to_string(count) + " symbols"
      );
    }
    block.symbol_.push_back(static_cast<std::size_t>(symbol(i)));
    block.bars_.push_back(bar_of(time(i), open(i), high(i), low(i), close(i), volume(i), s, i));
    block.ends_.push_back(atl::bar_period_end(block.bars_.back(), replay.interval(), replay.stamp()));
  }
  replay.feed_block(block);
}

/** @brief Shows the garbage collector the Python objects a replay's handlers keep. */
int replay_traverse(PyObject* self, visitproc visit, void* arg) {
  Py_VISIT(Py_TYPE(self));
  if (!nb::inst_ready(self)) {
    return 0;
  }
  return traverse(*nb::inst_ptr<Replay>(self), [&](PyObject* object) {
    Py_VISIT(object);
    return 0;
  });
}

int replay_clear(PyObject* self) {
  if (nb::inst_ready(self)) {
    nb::inst_ptr<Replay>(self)->clear();
  }
  return 0;
}

PyType_Slot replay_slots[] = {
  {Py_tp_traverse, reinterpret_cast<void*>(replay_traverse)},
  {Py_tp_clear, reinterpret_cast<void*>(replay_clear)},
  {0, nullptr},
};

} // namespace
} // namespace pyatl

void pyatl::bind_backtest(nb::module_& m) {
  nb::class_<Replay>(m, "Replay", nb::type_slots(replay_slots))
    .def("__init__", &make_replay, "strategy"_a, "symbols"_a, "settings"_a, "interval"_a, "stamp"_a)
    .def_prop_ro("symbols", &Replay::symbols)
    .def("feed_series", &Replay::feed_series, "series"_a)
    .def("feed_bars", &feed_bars, "symbol"_a, "time"_a, "open"_a, "high"_a, "low"_a, "close"_a, "volume"_a, "scale"_a)
    .def("finish", [](Replay& replay) {
      return to_dict(replay.finish());
    });
}
