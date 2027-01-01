#include "result.hpp"

#include <pyatl/live.hpp>

// Compiles Boost.JSON in, so a wheel needs no Boost library.
#include <algotradelib/charconv>

#include <boost/json/src.hpp>

#include <nanobind/stl/optional.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace nb = nanobind;
using namespace nb::literals;

NB_MODULE(_live, m) {
  m.doc() = "algotradelib's live run, driven by a Python strategy; it takes _core's types";
  m.def(
    "trade",
    [](
      nb::handle strategy, const std::vector<pyatl::Series>& series, const pyatl::Settings& settings, int warmup,
      const std::string& journal, const std::optional<std::string>& limit_offset
    ) {
      return pyatl::to_dict(
        pyatl::trade(strategy, series, settings, warmup, std::filesystem::u8path(journal), limit_offset)
      );
    },
    "strategy"_a, "series"_a, "settings"_a, "warmup"_a, "journal"_a, "limit_offset"_a.none()
  );
}
