#include "result.hpp"

#include <pyatl/brokers.hpp>
#include <pyatl/python_broker.hpp>

// Compiles Boost.JSON in, so a wheel needs no Boost library.
#include <algotradelib/charconv>

#include <boost/json/src.hpp>

#include <nanobind/stl/map.h>
#include <nanobind/stl/optional.h>
#include <nanobind/stl/pair.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>

#include <filesystem>
#include <string>
#include <utility>

namespace nb = nanobind;
using namespace nb::literals;

NB_MODULE(_brokers, m) {
  m.doc() = "algotradelib's live run at a broker, driven by a Python strategy";
  nb::class_<pyatl::BrokerRun>(m, "BrokerRun")
    .def(nb::init<>())
    .def_rw("broker", &pyatl::BrokerRun::broker)
    .def_rw("interval", &pyatl::BrokerRun::interval)
    .def_prop_rw(
      "journal", nullptr,
      [](pyatl::BrokerRun& asked, const std::string& text) {
        asked.journal = std::filesystem::u8path(text);
      }
    )
    .def_rw("env", &pyatl::BrokerRun::env)
    .def_rw("symbols", &pyatl::BrokerRun::symbols)
    .def_rw("warmup", &pyatl::BrokerRun::warmup)
    .def_rw("amounts", &pyatl::BrokerRun::amounts)
    .def_rw("max_orders_per_minute", &pyatl::BrokerRun::max_orders_per_minute)
    .def_prop_rw("lock_folder", nullptr, [](pyatl::BrokerRun& asked, const std::string& text) {
      asked.lock_folder = std::filesystem::u8path(text);
    });
  m.def(
    "trade",
    [](nb::handle strategy, const pyatl::BrokerRun& asked) {
      return pyatl::to_dict(pyatl::trade_at_broker(strategy, asked));
    },
    "strategy"_a, "asked"_a
  );
  m.def(
    "trade_python",
    [](nb::handle strategy, nb::handle broker, const pyatl::BrokerRun& asked) {
      return pyatl::to_dict(pyatl::trade_python(strategy, broker, asked));
    },
    "strategy"_a, "broker"_a, "asked"_a
  );
  m.def("names", &pyatl::broker_names);
  m.def("login_prompts", &pyatl::login_prompts, "broker"_a, "env"_a.none());
  m.def("login_document", &pyatl::login_document, "broker"_a, "env"_a, "answers"_a);
}
