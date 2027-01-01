#pragma once

#include <algotradelib/bindings_lite>

#include <nanobind/nanobind.h>

#include <cstddef>
#include <string>

namespace pyatl {

namespace atl = algotradelib;
namespace nb = nanobind;

using namespace atl::bindings;

/** What `<algotradelib/bindings_lite>` takes from Python. */
struct Package {
  static constexpr const char* name = "pyatl";
  static constexpr const char* none = "None";
  static constexpr std::size_t first_row = 0;
  using Error = nb::python_error;

  /** The exception's type and message, without its traceback. */
  static std::string describe(Error& error) noexcept {
    try {
      return std::string(nb::type_name(error.type()).c_str()) + ": " + nb::str(error.value()).c_str();
    } catch (...) {
    }
    try {
      return std::string(nb::type_name(error.type()).c_str());
    } catch (...) {
    }
    return "a Python exception";
  }
};

using Context = atl::bindings::Context<Package>;

} // namespace pyatl
