// pyatl._brokers: a run at one of the library's brokers, and the checks of its login. POSIX only.
#include "result.hpp"

#include <pyatl/brokers.hpp>

#include <nanobind/stl/optional.h>
#include <nanobind/stl/pair.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>

#include <utility>

namespace nb = nanobind;
using namespace nb::literals;

NB_MODULE(_brokers, m) {
  m.doc() = "algotradelib's live run at a broker, driven by a Python strategy";
  nb::class_<pyatl::BrokerRun>(m, "BrokerRun")
    .def(nb::init<>())
    .def_rw("broker", &pyatl::BrokerRun::broker)
    .def_rw("interval", &pyatl::BrokerRun::interval)
    .def_rw("journal", &pyatl::BrokerRun::journal)
    .def_rw("env", &pyatl::BrokerRun::env)
    .def_rw("symbols", &pyatl::BrokerRun::symbols)
    .def_rw("warmup", &pyatl::BrokerRun::warmup)
    .def_rw("cash", &pyatl::BrokerRun::cash)
    .def_rw("commission", &pyatl::BrokerRun::commission)
    .def_rw("min_commission", &pyatl::BrokerRun::min_commission)
    .def_rw("sell_tax", &pyatl::BrokerRun::sell_tax)
    .def_rw("limit_offset", &pyatl::BrokerRun::limit_offset)
    .def_rw("max_order_value", &pyatl::BrokerRun::max_order_value)
    .def_rw("max_position", &pyatl::BrokerRun::max_position)
    .def_rw("max_gross_exposure", &pyatl::BrokerRun::max_gross_exposure)
    .def_rw("max_orders_per_minute", &pyatl::BrokerRun::max_orders_per_minute);
  m.def(
    "trade",
    [](nb::handle strategy, const pyatl::BrokerRun& asked) {
      return pyatl::to_dict(pyatl::trade_at_broker(strategy, asked));
    },
    "strategy"_a, "asked"_a
  );
  m.def("names", &pyatl::broker_names);
  m.def("login_prompts", &pyatl::login_prompts, "broker"_a, "env"_a.none());
  m.def("login_document", &pyatl::login_document, "broker"_a, "env"_a, "answers"_a);
}
