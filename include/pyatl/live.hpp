#pragma once

#include <pyatl/adapters.hpp>

#include <algotradelib/bindings>

#include <nanobind/nanobind.h>
#include <nanobind/stl/optional.h>
#include <nanobind/stl/string.h>

#include <exception>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pyatl {

/** What a live run takes from Python, and the first exception of the run. Use it with the GIL held, except where noted. */
class LiveRun : public Package {
public:
  static constexpr const char* lock_folder = "pyatl";
  static constexpr const char* lock_holders = "pyatl";
  /** cmdatl's, so that one key has one token on the computer. */
  static constexpr const char* cache_folder = "cmdatl";
  static constexpr const char* stopped_by = "Ctrl-C";
  static constexpr const char* login_function = "pyatl.login";

  /** @param interrupt_ends Whether a `KeyboardInterrupt` is the normal stop and not a failure. */
  explicit LiveRun(bool interrupt_ends) : interrupt_ends_(interrupt_ends) {}

  /** Takes the GIL itself. */
  static void print(const std::string& line) {
    nb::gil_scoped_acquire gil;
    PySys_FormatStderr("pyatl: %s\n", line.c_str());
  }

  /** The document pyatl's `_login.stored` gives, or none. @throws What it says to raise, which holds no login. */
  static std::optional<std::string> stored_login(const std::string& name) {
    const auto answer = nb::module_::import_("pyatl._login").attr("stored")(name);
    if (const nb::object problem = answer[1]; !problem.is_none()) {
      PyErr_SetObject(reinterpret_cast<PyObject*>(Py_TYPE(problem.ptr())), problem.ptr());
      throw nb::python_error();
    }
    return nb::cast<std::optional<std::string>>(answer[0]);
  }

  /** Needs no GIL. */
  atl::runner::StopSource& stop() noexcept {
    return stop_;
  }

  /** Needs no GIL. */
  bool raised() const noexcept {
    return error_.has_value();
  }

  /** Needs no GIL. */
  bool interrupted() const noexcept {
    return interrupted_;
  }

  void keep(nb::python_error&& error) {
    stop_.request(atl::runner::StopIntent::WITHDRAW);
    if (interrupt_ends_ && error.matches(PyExc_KeyboardInterrupt)) {
      interrupted_ = true;
    } else if (!error_) {
      error_.emplace(std::move(error));
    }
  }

  /** Raises what Python's signal handlers raise, or a Ctrl-C a broker's own call met; takes the GIL itself. */
  void check_start() {
    nb::gil_scoped_acquire gil;
    if (interrupted_) {
      PyErr_SetNone(PyExc_KeyboardInterrupt);
    }
    if (interrupted_ || PyErr_CheckSignals() != 0) {
      throw nb::python_error();
    }
  }

  void begin() const noexcept {}

  /** The strategy is checked after the login. */
  void before_login() const noexcept {}

  /** Runs Python's signal handlers and keeps what they raise; takes the GIL itself. */
  void check_signals() {
    nb::gil_scoped_acquire gil;
    if (PyErr_CheckSignals() != 0) {
      keep(nb::python_error());
    }
  }

  /** Calls `handler` with the GIL, and nothing once the run has failed. */
  template <class Handler>
  bool call(Handler handler) {
    if (raised() || interrupted()) {
      return false;
    }
    nb::gil_scoped_acquire gil;
    try {
      handler();
    } catch (nb::python_error& error) {
      keep(std::move(error));
      return false;
    }
    return true;
  }

  template <class Body>
  static decltype(auto) released(Body body) {
    nb::gil_scoped_release released;
    return body();
  }

  [[noreturn]] void raise(const std::string& note) {
    if (!note.empty()) {
      try {
        error_->value().attr("add_note")(note.c_str());
      } catch (const std::exception&) {
        // A failed note never replaces the strategy's exception.
      }
    }
    throw std::move(*error_);
  }

private:
  atl::runner::StopSource stop_;
  bool interrupt_ends_;
  std::optional<nb::python_error> error_;
  bool interrupted_{false};
};

/** Trades daily bars on a new mock market until they end. Call it with the GIL held; the run releases it. */
inline TradeResult trade(
  nb::handle strategy, const std::vector<Series>& data, const Settings& settings, int warmup,
  const std::filesystem::path& journal_path, const std::optional<std::string>& limit_offset
) {
  TargetPricing(limit_offset).read(); // before the warm-up is checked
  Handlers handlers(strategy, ids_of(settings, data), currency_of(settings));
  LiveRun run(false);
  return hold_back<PyOnBar, PyOnBars>(handlers, run, limit_offset, [&](auto held) {
    return atl::bindings::trade(std::move(held), run, data, settings, warmup, journal_path);
  });
}

/** Calls `trade` with the strategy held back and its `LiveRun`, for a run at a broker. Call it with the GIL held. */
template <class Trade>
TradeResult at_market(nb::handle strategy, const atl::BrokerMarket& market, const BrokerRun& asked, Trade trade) {
  Handlers handlers(strategy, ids_of(market, asked.symbols_), atl::Currency(std::string(market.currency_)));
  LiveRun run(true);
  return hold_back<PyOnBar, PyOnBars>(handlers, run, asked.amount("limit_offset"), [&](auto held) {
    return trade(std::move(held), run);
  });
}

/** Trades at a built-in broker until a stop. **This places orders.** Call it with the GIL held, on the main thread. */
inline TradeResult trade_at_broker(nb::handle strategy, const BrokerRun& asked) {
  return at_broker(asked.broker_, [&](auto tag) {
    using Client = typename decltype(tag)::type;
    return at_market(strategy, *SetupOf<Client>::market, asked, [&asked](auto held, LiveRun& run) {
      return trade_at<Client>(std::move(held), run, asked);
    });
  });
}

} // namespace pyatl
