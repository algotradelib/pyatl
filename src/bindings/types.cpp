// Bar and Context, as a strategy handler receives them.
#include "bindings.hpp"

#include <pyatl/views.hpp>

#include <nanobind/stl/optional.h>
#include <nanobind/stl/string.h>

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>

namespace nb = nanobind;
using namespace nb::literals;

namespace pyatl {
namespace {

/** An `int` as a quantity: another type raises TypeError, an `int` past 64 bits ValueError. */
std::int64_t quantity_of(nb::handle value) {
  const auto index = nb::steal(PyNumber_Index(value.ptr()));
  if (!index.is_valid()) {
    throw nb::python_error();
  }
  const auto quantity = PyLong_AsLongLong(index.ptr());
  if (quantity == -1 && PyErr_Occurred() != nullptr) {
    PyErr_Clear();
    throw std::invalid_argument("quantity is out of range");
  }
  return quantity;
}

template <atl::OrderSide Side>
void order(Context& ctx, const std::string& symbol, nb::handle quantity, std::optional<double> limit) {
  ctx.order(Side, symbol, quantity_of(quantity), limit);
}

} // namespace
} // namespace pyatl

void pyatl::bind_types(nb::module_& m) {
  nb::class_<Bar>(
    m, "Bar",
    "One bar, as a strategy handler receives it.\n\n"
    "The replay reuses bar objects from call to call: keep the numbers, not the object.\n\n"
    "Attributes\n"
    "----------\n"
    "symbol : str\n"
    "    The symbol the bar is for.\n"
    "time : int\n"
    "    The period end, ns since the epoch (UTC).\n"
    "open : float\n"
    "    The open price; NaN when the source has no open.\n"
    "high, low, close : float\n"
    "    The high, low and close prices.\n"
    "volume : float\n"
    "    The volume traded.\n"
  )
    .def_ro("symbol", &Bar::symbol, "The symbol the bar is for.")
    .def_ro("time", &Bar::time, "The period end, ns since the epoch (UTC).")
    .def_ro("open", &Bar::open, "The open price; NaN when the source has no open.")
    .def_ro("high", &Bar::high, "The high price.")
    .def_ro("low", &Bar::low, "The low price.")
    .def_ro("close", &Bar::close, "The close price.")
    .def_ro("volume", &Bar::volume, "The volume traded.")
    .def("__repr__", [](const Bar& b) {
      return "Bar(" + b.symbol + ", time=" + std::to_string(b.time) + ", close=" + std::to_string(b.close) + ")";
    });

  nb::class_<Context>(
    m, "Context",
    "The running replay, as a strategy handler sees it.\n\n"
    "Valid only inside the handler call that received it; afterwards every method raises\n"
    "RuntimeError.\n\n"
    "Attributes\n"
    "----------\n"
    "now : int\n"
    "    The replay's clock: the end of the period being handled, ns since the epoch (UTC).\n"
  )
    .def_prop_ro(
      "now", &Context::now, "The replay's clock: the end of the period being handled, ns since the epoch (UTC)."
    )
    .def(
      "target", &Context::target, "symbol"_a, "quantity"_a,
      "Hold a number of shares of a symbol.\n\n"
      "The runner sends the orders the difference from the current position and working orders needs; a\n"
      "target set at a bar's close fills at the next bar's open (with `fill=\"decision-close\"`, at the\n"
      "symbol's last observed close when the target was set; with `fill=\"next-close\"`, at the next bar's\n"
      "close). Set it once per symbol in a handler call: the orders of two targets can add up.\n\n"
      "Parameters\n"
      "----------\n"
      "symbol : str\n"
      "    One of the replay's symbols.\n"
      "quantity : int\n"
      "    The shares to hold; 0 closes the position. Below zero is a short position, refused\n"
      "    (`quantity_not_sellable`) unless the replay was made with `shorts=True`; the whole sale is\n"
      "    refused, so a long position is not closed either.\n\n"
      "Raises\n"
      "------\n"
      "ValueError\n"
      "    If the symbol is not one of the replay's, or this handler call already bought or sold it.\n"
    )
    .def(
      "buy", &order<atl::OrderSide::BUY>, "symbol"_a, "quantity"_a, nb::kw_only(), "limit"_a = nb::none(),
      nb::sig("def buy(self, symbol: str, quantity: int, *, limit: float | None = None) -> None"),
      "Submit one order to buy a number of shares, good for the day.\n\n"
      "Every call is one more order. A backtest can work several for one symbol; `trade()` sends one per\n"
      "symbol and drops the others until that one is accounted for, and drops an order made in `on_start`.\n"
      "`position` shows an order only once it fills.\n\n"
      "Parameters\n"
      "----------\n"
      "symbol : str\n"
      "    One of the replay's symbols.\n"
      "quantity : int\n"
      "    The shares to buy, above 0.\n"
      "limit : float, optional\n"
      "    The highest price to pay, rounded down to the tick grid; within floating-point error of a whole\n"
      "    won, it counts as that won first. None is a market order, which fills as a target's does.\n\n"
      "Raises\n"
      "------\n"
      "ValueError\n"
      "    If the symbol is not one of the replay's or has a target in this handler call, the quantity is\n"
      "    not above 0, or the limit is not finite and above 0, rounded too. Nothing is submitted.\n"
      "TypeError\n"
      "    If the quantity is not an int.\n"
    )
    .def(
      "sell", &order<atl::OrderSide::SELL>, "symbol"_a, "quantity"_a, nb::kw_only(), "limit"_a = nb::none(),
      nb::sig("def sell(self, symbol: str, quantity: int, *, limit: float | None = None) -> None"),
      "Submit one order to sell a number of shares, good for the day.\n\n"
      "As `buy`. Selling more than is held is refused whole, unless the replay was made with\n"
      "`shorts=True`.\n\n"
      "Parameters\n"
      "----------\n"
      "symbol : str\n"
      "    One of the replay's symbols.\n"
      "quantity : int\n"
      "    The shares to sell, above 0.\n"
      "limit : float, optional\n"
      "    The lowest price to take, rounded up to the tick grid; within floating-point error of a whole\n"
      "    won, it counts as that won first. None is a market order.\n\n"
      "Raises\n"
      "------\n"
      "ValueError\n"
      "    As `buy`.\n"
      "TypeError\n"
      "    As `buy`.\n"
    )
    .def(
      "position", &Context::position, "symbol"_a,
      "The net quantity held of a symbol.\n\n"
      "Parameters\n"
      "----------\n"
      "symbol : str\n"
      "    One of the replay's symbols.\n\n"
      "Returns\n"
      "-------\n"
      "float\n"
      "    Shares held, 0 when none, negative for a short.\n"
    )
    .def(
      "cash", &Context::cash,
      "Cash in the replay's currency (KRW).\n\n"
      "Returns\n"
      "-------\n"
      "float or None\n"
      "    The cash, or None if none is recorded; it includes short sale proceeds.\n"
    );
}
