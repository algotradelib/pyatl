#include "result.hpp"

#include <pyatl/live.hpp>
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
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nb = nanobind;
using namespace nb::literals;

NB_MODULE(_brokers, m) {
  m.doc() = "algotradelib's live run at a broker, driven by a Python strategy";
  nb::class_<pyatl::BrokerRun>(m, "BrokerRun")
    .def(nb::init<>())
    .def_rw("broker", &pyatl::BrokerRun::broker_)
    .def_rw("interval", &pyatl::BrokerRun::interval_)
    .def_prop_rw(
      "journal", nullptr,
      [](pyatl::BrokerRun& asked, const std::string& text) {
        asked.journal_ = std::filesystem::u8path(text);
      }
    )
    .def_rw("env", &pyatl::BrokerRun::env_)
    .def_rw("symbols", &pyatl::BrokerRun::symbols_)
    .def_rw("warmup", &pyatl::BrokerRun::warmup_)
    .def_rw("amounts", &pyatl::BrokerRun::amounts_)
    .def_rw("max_orders_per_minute", &pyatl::BrokerRun::max_orders_per_minute_)
    .def_prop_rw("lock_folder", nullptr, [](pyatl::BrokerRun& asked, const std::string& text) {
      asked.lock_folder_ = std::filesystem::u8path(text);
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
  m.def(
    "login_prompts",
    [](const std::string& broker, const std::optional<std::string>& env) {
      return pyatl::login_prompts(pyatl::Package{}, broker, env);
    },
    "broker"_a, "env"_a.none()
  );
  m.def(
    "login_document",
    [](const std::string& broker, const std::string& env, const std::vector<std::string>& answers) {
      return pyatl::login_document(pyatl::Package{}, broker, env, answers);
    },
    "broker"_a, "env"_a, "answers"_a
  );
}
