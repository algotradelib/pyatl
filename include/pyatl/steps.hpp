// A run at a broker: the library's live run behind a gate that keeps it to its own orders. POSIX only.
#pragma once

#include <pyatl/live.hpp>

#include <algotradelib/broker>
#include <algotradelib/live>
#include <algotradelib/network>
#include <algotradelib/runner>

#include <nanobind/nanobind.h>

#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <exception>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <ratio>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pyatl {

/** @brief What the gate asks of the broker. */
struct RunFacts {
  /** @brief Whether an order's reference never names another order (`BrokerSetup::unique_order_references`). */
  bool unique_references{false};
  /** @brief The offset from UTC that dates the market's day. */
  std::chrono::minutes utc_offset{0};
};

/** @brief What `trade()` is given for a broker; amounts are exact decimal text. */
struct BrokerRun {
  std::string broker, interval, journal;
  std::optional<std::string> env;
  std::vector<std::string> symbols;
  int warmup{0};
  std::map<std::string, std::string> amounts; // such as "cash"; none given, none here
  std::optional<std::size_t> max_orders_per_minute;
  std::string lock_folder; // empty: `pyatl::lock_folder()`

  std::optional<std::string> amount(const char* name) const {
    const auto found = amounts.find(name);
    return found != amounts.end() ? std::optional(found->second) : std::nullopt;
  }
};

/** @brief The run's limits; where the broker states no buying power, `cash` bounds the run's buys. */
inline atl::strategy::RiskLimits limits_of(const BrokerRun& asked, bool states_buying_power, atl::Currency currency) {
  const auto exact = [&asked](const char* name) {
    const auto text = asked.amount(name);
    return text ? std::optional(atl::Decimal64::parse(*text)) : std::nullopt;
  };
  atl::strategy::RiskLimits limits;
  limits.max_order_notional_ = exact("max_order_value");
  limits.max_position_quantity_ = exact("max_position");
  limits.max_gross_exposure_ = exact("max_gross_exposure");
  limits.max_orders_per_window_ = asked.max_orders_per_minute;
  limits.enforce_buying_power_ = states_buying_power;
  const auto cash = exact("cash");
  if (states_buying_power == cash.has_value()) {
    throw std::invalid_argument(
      states_buying_power ?
        "cash is for a broker that states no buying power" :
        "this broker states no buying power: give cash, what the run may spend"
    );
  }
  if (!cash) {
    if (asked.amount("commission") || asked.amount("min_commission") || asked.amount("sell_tax")) {
      throw std::invalid_argument("commission, min_commission and sell_tax are for a run with cash");
    }
    return limits;
  }
  limits.run_budget_ = atl::Money{*cash, std::move(currency)};
  atl::strategy::RunFees fees;
  fees.commission_rate_ = exact("commission").value_or(fees.commission_rate_);
  fees.commission_minimum_ = exact("min_commission").value_or(fees.commission_minimum_);
  fees.sell_tax_rate_ = exact("sell_tax");
  limits.run_fees_ = fees;
  return limits;
}

/**
 * @brief A run's settings at `broker`, which trades `market`, with cmdatl's cadences and closing.
 * @param supported Whether the broker gives bars of an interval.
 * @throws std::invalid_argument for an interval it does not give or a run does not trade, and as `limits_of`.
 */
template <class Supported>
atl::live::RunSettings broker_settings(
  const BrokerRun& asked, const std::string& broker, const atl::BrokerMarket& market, bool states_buying_power,
  Supported supported
) {
  atl::live::RunSettings run;
  run.interval_ = parse_interval(asked.interval);
  if (!atl::live::trades_interval(run.interval_)) {
    throw std::invalid_argument(
      "interval '" + asked.interval + "': a run trades bars of " + std::string(atl::live::traded_intervals)
    );
  }
  if (!supported(run.interval_)) {
    throw std::invalid_argument("interval '" + asked.interval + "' is not available at " + broker);
  }
  for (const auto& symbol : asked.symbols) {
    run.universe_.push_back(atl::InstrumentId{market.country_, market.venue_, symbol});
  }
  run.country_ = market.country_;
  run.currency_ = atl::Currency(std::string(market.currency_));
  run.window_ = atl::live::session_window(market);
  run.limits_ = limits_of(asked, states_buying_power, run.currency_);
  run.schedule_.tick_ = std::chrono::seconds(10);
  run.schedule_.holdings_ = run.schedule_.working_orders_ = run.schedule_.buying_power_ = std::chrono::seconds(10);
  run.schedule_.bars_ = atl::bar_interval_length(run.interval_) ? std::chrono::seconds(10) : std::chrono::seconds(60);
  run.schedule_.data_ = std::chrono::seconds(60);
  run.closing_wait_ = std::chrono::seconds(30);
  run.final_rounds_ = 20;
  run.final_step_ = std::chrono::seconds(3);
  return run;
}

/** @brief Makes `folder`, its missing parts for this user alone. @throws std::runtime_error unless it is theirs alone. */
inline void private_folder(const std::filesystem::path& folder) {
  if (const int error = atl::network::make_private_folders(folder)) {
    throw std::runtime_error("the folder " + folder.string() + " could not be made: " + std::strerror(error));
  }
  const int opened = ::open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  const bool alone = opened >= 0 && atl::network::owned_privately(opened, S_IFDIR);
  if (opened >= 0) {
    ::close(opened);
  }
  if (!alone) {
    throw std::runtime_error("the folder " + folder.string() + " is not a folder of yours alone");
  }
}

/** @brief The runs' lock folder, in the home the account database names for this user; not made here. */
inline std::filesystem::path lock_folder() {
  passwd entry{};
  passwd* user = nullptr;
  std::vector<char> text(16384);
  if (
    ::getpwuid_r(::geteuid(), &entry, text.data(), text.size(), &user) != 0 || user == nullptr ||
    user->pw_dir == nullptr || user->pw_dir[0] != '/'
  ) {
    throw std::runtime_error("the account database names no absolute home folder for this user");
  }
  return std::filesystem::path(user->pw_dir) / ".local/state/pyatl";
}

/** @brief The lock folder a run asked for, else `lock_folder()`. */
inline std::filesystem::path lock_folder_of(const BrokerRun& asked) {
  return asked.lock_folder.empty() ? lock_folder() : std::filesystem::path(asked.lock_folder);
}

/** @brief Held by one run at a time; the file stays. @throws std::runtime_error at once if another run holds it. */
class RunLock {
public:
  RunLock(const std::filesystem::path& folder, const std::string& name)
  : lock_((folder.lexically_normal() / (name + ".lock")).string()) {
    private_folder(folder);
    const auto never = [] {
      return false;
    };
    const auto taken = lock_.acquire(std::chrono::milliseconds(0), std::chrono::milliseconds(1), never, never);
    if (taken == Lock::Outcome::BUSY) {
      throw std::runtime_error("another pyatl run trades at " + name);
    }
    if (taken == Lock::Outcome::NOT_SINGLE) {
      throw std::runtime_error("the lock " + lock_.path() + " is not a regular file with one name");
    }
    if (taken != Lock::Outcome::HELD) {
      throw std::runtime_error(
        "the lock " + lock_.path() + " could not be taken: " + std::strerror(lock_.error_number())
      );
    }
  }

private:
  using Lock = atl::runner::FileLock<>;
  Lock lock_;
};

/**
 * @brief The run's only way to place or cancel.
 *
 * An order is the run's own while the broker's acknowledgement of its reference to this process lasts: for the process
 * where references are unique, else for the market day on which it was both sent and acknowledged; two listed rows under
 * one reference are neither's, nor is a row on another instrument than the acknowledged one. Nothing is placed after
 * `close`, nor on a symbol where another order rests, nor on one whose cancel was refused or failed while a listing still
 * shows that order.
 */
template <class Session, class Clock>
class Gate {
public:
  using Caps = typename Session::Caps;
  using BrokerTag = typename Session::BrokerTag;
  using Traits = typename Session::Traits;
  using Ref = typename Session::Ref;
  using Row = typename decltype(std::declval<Session&>().working_orders().value().orders_)::value_type;
  static_assert(Caps::has_working_orders, "the gate holds symbols from the broker's working orders");

  Gate(Session& session, RunFacts facts, const Clock& clock, const atl::runner::StopSource& stop)
  : session_(&session), facts_(facts), clock_(&clock), stop_(&stop) {}

  auto place(atl::OrderRequest order) {
    using Answer = decltype(session_->place(order));
    if (closed_ || held(order.instrument_)) {
      return Answer(refusal("not sent: the run has ended, or this symbol is held"));
    }
    const auto asked = today();
    const auto instrument = order.instrument_;
    auto answer = session_->place(std::move(order));
    if (answer && !answer.value().ref_.primary_.empty()) {
      acknowledged_.push_back({answer.value().ref_, instrument, asked, facts_.unique_references || asked == today()});
    }
    return answer;
  }

  auto cancel(const Ref& ref, const atl::AmendInstruction& instruction) {
    using Answer = decltype(session_->cancel(ref, instruction));
    const bool own = owns(ref);
    auto answer =
      own ? session_->cancel(ref, instruction) : Answer(refusal("not sent: the order is not this run's own"));
    if (!answer) {
      if (
        !own && stop_->requested() &&
        std::find(refused_at_stop_.begin(), refused_at_stop_.end(), ref) == refused_at_stop_.end()
      ) {
        refused_at_stop_.push_back(ref);
      }
      for (const auto& ack : acknowledged_) {
        if (ack.ref == ref) {
          failed_.emplace_back(ref, ack.instrument);
        }
      }
      for (const auto& row : listed_) {
        if (row.ref_ == ref) {
          failed_.emplace_back(ref, row.order_.instrument_);
        }
      }
    }
    return answer;
  }

  /** @brief Refuses every later placement; reads still pass. */
  void close() noexcept {
    closed_ = true;
  }

  /** @brief Whether the run may cancel the order, checked now. */
  bool owns(const Ref& ref) const {
    const auto matches = [&ref](const Row& row) {
      return row.ref_ == ref;
    };
    const auto row = std::find_if(listed_.begin(), listed_.end(), matches);
    const auto day = today();
    return std::count_if(listed_.begin(), listed_.end(), matches) <= 1 &&
      std::any_of(acknowledged_.begin(), acknowledged_.end(), [&](const Ack& ack) {
        return ack.ref == ref && ack.proved && (facts_.unique_references || ack.day == day) &&
          (row == listed_.end() || row->order_.instrument_ == ack.instrument);
      });
  }

  /** @brief Whether a listed order was ever acknowledged to this run, its own or no longer provably so. */
  bool lists_its_own() const {
    return std::any_of(listed_.begin(), listed_.end(), [this](const Row& row) {
      return acknowledged(row.ref_);
    });
  }

  /** @brief The cancels refused at the stop as another's, but for any `obligations` name. */
  template <class Obligations>
  std::size_t others(const Obligations& obligations) const {
    return std::count_if(refused_at_stop_.begin(), refused_at_stop_.end(), [&](const Ref& ref) {
      return !acknowledged(ref) && std::none_of(obligations.begin(), obligations.end(), [&](const auto& owed) {
        return owed.order_id_ == ref.primary_;
      });
    });
  }

  /** @brief The latest successful listing, every order in it. */
  const std::vector<Row>& listed() const noexcept {
    return listed_;
  }

  auto holdings() {
    return session_->holdings();
  }
  auto buying_power(atl::Currency currency) {
    return session_->buying_power(std::move(currency));
  }
  auto sellable_quantity(atl::InstrumentId instrument) {
    return session_->sellable_quantity(std::move(instrument));
  }
  auto order_history(const atl::OrderHistoryQuery& query) {
    return session_->order_history(query);
  }
  auto working_orders() {
    auto answer = session_->working_orders();
    if (answer) {
      listed_ = answer.value().orders_;
      held_.clear();
      for (const auto& row : listed_) {
        if (!owns(row.ref_)) {
          held_.push_back(row.order_.instrument_);
        }
      }
      failed_.erase(
        std::remove_if(
          failed_.begin(), failed_.end(),
          [this](const auto& failed) {
            return std::none_of(listed_.begin(), listed_.end(), [&](const Row& row) {
              return row.ref_ == failed.first;
            });
          }
        ),
        failed_.end()
      );
    }
    return answer;
  }

private:
  struct Ack {
    Ref ref;
    atl::InstrumentId instrument;
    long long day; // the market day it was sent on
    bool proved; // acknowledged on that day too, or references are unique
  };

  bool held(const atl::InstrumentId& instrument) const {
    return std::find(held_.begin(), held_.end(), instrument) != held_.end() ||
      std::any_of(failed_.begin(), failed_.end(), [&](const auto& failed) {
        return failed.second == instrument;
      });
  }

  bool acknowledged(const Ref& ref) const {
    return std::any_of(acknowledged_.begin(), acknowledged_.end(), [&](const Ack& ack) {
      return ack.ref == ref;
    });
  }

  long long today() const {
    using Days = std::chrono::duration<long long, std::ratio<86400>>;
    return std::chrono::floor<Days>(clock_->now().time_since_epoch() + facts_.utc_offset).count();
  }

  static atl::BrokerError refusal(const char* message) {
    atl::BrokerError error;
    error.category_ = atl::ErrorCategory::INVALID_ARGUMENT;
    error.reached_broker_ = false;
    error.message_ = message;
    return error;
  }

  Session* session_;
  RunFacts facts_;
  const Clock* clock_;
  const atl::runner::StopSource* stop_;
  std::vector<Ack> acknowledged_;
  std::vector<Row> listed_;
  std::vector<atl::InstrumentId> held_; // no placement on these until the next listing
  std::vector<std::pair<Ref, atl::InstrumentId>> failed_; // refused or failed cancels, while listed
  std::vector<Ref> refused_at_stop_;
  bool closed_{false};
};

/** @brief Raises what Python's signal handlers raise; takes the GIL itself. */
inline void raise_signals() {
  nb::gil_scoped_acquire gil;
  if (PyErr_CheckSignals() != 0) {
    throw nb::python_error();
  }
}

/** @brief Where a run at a broker reads the time and waits: real time, unless a test gives its own. */
struct RunTime {
  std::function<TimePoint()> now = [] {
    return std::chrono::system_clock::now();
  };
  std::function<std::chrono::steady_clock::time_point()> monotonic = [] {
    return std::chrono::steady_clock::now();
  };
  std::function<void(std::chrono::nanoseconds)> sleep = [](std::chrono::nanoseconds duration) {
    std::this_thread::sleep_for(duration);
  };
};

/** @brief `time`, in waits short enough to see Ctrl-C; the first wait after it returns at once, as cmdatl's. */
inline auto broker_clock(Failure& failure, const RunTime& time = {}) {
  auto signalled = [&failure] {
    failure.check_signals();
    return failure.interrupted() || failure.raised();
  };
  return atl::runner::SlicedClock(
    atl::runner::WakeOnce<decltype(signalled)>{signalled}, INTERRUPT_EVERY, time.now, time.monotonic, time.sleep
  );
}

/** @brief Real time for the reads before the run, where Ctrl-C raises. */
inline auto start_clock() {
  return atl::runner::SlicedClock(
    [] {
      raise_signals();
      return false;
    },
    INTERRUPT_EVERY
  );
}

/** @brief A read before the run, tried again within `StartRetries{}`; Ctrl-C or a failure ends the start. */
template <class Ask>
auto read_at_start(const std::string& what, Ask ask, atl::live::StartBudget& budget) {
  raise_signals();
  auto answer = [&] {
    nb::gil_scoped_release released; // the signal checks and notes take it
    auto clock = start_clock();
    const auto note = [&what](const atl::live::StartWait& wait) {
      note_start_wait(what, wait);
    };
    return atl::live::read_at_start(ask, clock, note, budget, atl::live::StartRetries{}, [] {
      return false; // the clock raises
    });
  }();
  raise_signals(); // so that a failed read does not hide Ctrl-C
  if (!answer.answer_) {
    const auto& error = answer.answer_.error();
    const auto text = what + " could not be read: " + error.message_;
    if (error.category_ == atl::ErrorCategory::INVALID_ARGUMENT && !error.reached_broker_) {
      throw std::invalid_argument(text);
    }
    throw std::runtime_error(text);
  }
  return std::move(answer.answer_.value());
}

/**
 * @brief Trades at `session` until Ctrl-C, which withdraws the run's orders. **This places orders.**
 *
 * Call it with the GIL held, on the main thread; the run releases it.
 * @param market Where bars, reference data and the calendar are read; may be `session`.
 * @param scope The broker, environment and account the journal belongs to.
 * @param settings Its `bar_count_` and `opening_` are set here.
 * @param warmup How many finished bars the strategy sees before the first it may trade on.
 * @param clock_of Called with the run's `Failure&`, returns its clock.
 * @param budget The trading session's start waits already used.
 * @param market_budget The market session's; may be `budget`.
 * @param phase_note As `trade_live`'s.
 * @return The result, which lists the others' orders left on the run's symbols.
 */
template <class Session, class Market, class ClockOf>
TradeResult run_steps(
  nb::handle strategy, Session& session, Market& market, const std::string& journal_path, const std::string& scope,
  atl::live::RunSettings settings, int warmup, RunFacts facts, const std::optional<std::string>& limit_offset,
  ClockOf clock_of, atl::live::StartBudget& budget, atl::live::StartBudget& market_budget,
  const std::function<bool()>& phase_note = {}
) {
  if (warmup < 0) {
    throw std::invalid_argument("warmup is 0 or more");
  }
  settings.bar_count_ = warmup + 2; // one row may be unfinished, and one may be the first to trade
  TargetPricing pricing(limit_offset);
  std::unordered_map<std::string, atl::InstrumentId> ids;
  for (const auto& id : settings.universe_) {
    ids.emplace(id.symbol_, id);
  }
  Handlers handlers(strategy, ids, settings.currency_);
  atl::runner::StopSource stop;
  Failure failure(stop, true);
  auto clock = clock_of(failure);
  const TimePoint first_trading_end = clock.now() + TimePoint::duration{1};

  atl::runner::FileJournal journal(journal_path, scope);
  if (!journal.open()) {
    throw std::invalid_argument(journal.rejection());
  }
  // Read under the journal's lock: a run it opened goes on with its own balance.
  if (settings.limits_.run_budget_) {
    settings.opening_.emplace().resume_ = atl::runner::latest_run_opening(journal.replay()).has_value();
  }
  Gate<Session, decltype(clock)> gate(session, facts, clock, stop);
  const auto on_symbols = [&] {
    std::vector<OpenOrder> found;
    for (const auto& row : gate.listed()) {
      const auto& order = row.order_;
      const auto& universe = settings.universe_;
      if (std::count(universe.begin(), universe.end(), order.instrument_) != 0) {
        found.push_back(
          {order.instrument_.symbol_, side_text(order.side_), row.ref_.primary_, order.quantity_, order.price_}
        );
      }
    }
    return found;
  };
  try {
    (void)read_at_start(
      "the broker's orders",
      [&] {
        return gate.working_orders();
      },
      budget
    );
  } catch (const std::exception&) {
    if (failure.interrupted()) { // a broker written in Python kept Ctrl-C from its own call
      PyErr_SetNone(PyExc_KeyboardInterrupt);
      throw nb::python_error();
    }
    throw;
  }
  for (const auto& order : on_symbols()) {
    throw std::runtime_error(
      "an order rests on " + order.symbol + " (order id " + order.order_id + "): cancel it, then start again"
    );
  }

  auto ended = trade_live(
    handlers, failure, pricing, first_trading_end, gate, market, journal, settings, stop, clock, &market_budget,
    [&gate](const auto& runner) {
      return gate.others(runner.obligations());
    },
    [&gate] {
      return gate.working_orders() && !gate.lists_its_own();
    },
    "the run",
    [&] {
      std::string text;
      for (const auto& order : on_symbols()) {
        text += "; resting: " + order.side + " " + order.quantity.str() + " " + order.symbol + " (order id " +
          order.order_id + ")";
      }
      return text + " (journal: " + journal_path + ")";
    },
    phase_note
  );
  TradeResult out;
  out.ending = std::move(ended.ending);
  out.refused = ended.refused;
  out.cash = ended.cash;
  out.open_orders = on_symbols(); // the run's own are gone
  return out;
}

} // namespace pyatl
