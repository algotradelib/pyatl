// A run at a broker, in the library's steps: a stop leaves the resting orders and reports them. POSIX only.
#pragma once

#include <pyatl/live.hpp>

#include <algotradelib/broker>
#include <algotradelib/live>

#include <nanobind/nanobind.h>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <optional>
#include <ratio>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pyatl {

/** @brief Why the gate refused once the run is stopping; the result leaves such an order out. */
inline constexpr const char* NOT_SENT = "not sent: the run is stopping";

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
  std::optional<std::string> cash, commission, min_commission, sell_tax, limit_offset;
  std::optional<std::string> max_order_value, max_position, max_gross_exposure;
  std::optional<std::size_t> max_orders_per_minute;
};

/** @brief The run's limits; where the broker states no buying power, `cash` bounds the run's buys. */
inline atl::strategy::RiskLimits limits_of(const BrokerRun& asked, bool states_buying_power, atl::Currency currency) {
  const auto exact = [](const std::optional<std::string>& text) {
    return text ? std::optional(atl::Decimal64::parse(*text)) : std::nullopt;
  };
  atl::strategy::RiskLimits limits;
  limits.max_order_notional_ = exact(asked.max_order_value);
  limits.max_position_quantity_ = exact(asked.max_position);
  limits.max_gross_exposure_ = exact(asked.max_gross_exposure);
  limits.max_orders_per_window_ = asked.max_orders_per_minute;
  limits.enforce_buying_power_ = states_buying_power;
  if (states_buying_power == asked.cash.has_value()) {
    throw std::invalid_argument(
      states_buying_power ?
        "cash is for a broker that states no buying power" :
        "this broker states no buying power: give cash, what the run may spend"
    );
  }
  if (!asked.cash) {
    if (asked.commission || asked.min_commission || asked.sell_tax) {
      throw std::invalid_argument("commission, min_commission and sell_tax are for a run with cash");
    }
    return limits;
  }
  limits.run_budget_ = atl::Money{*exact(asked.cash), std::move(currency)};
  atl::strategy::RunFees fees;
  fees.commission_rate_ = exact(asked.commission).value_or(fees.commission_rate_);
  fees.commission_minimum_ = exact(asked.min_commission).value_or(fees.commission_minimum_);
  fees.sell_tax_rate_ = exact(asked.sell_tax);
  limits.run_fees_ = fees;
  return limits;
}

/** @brief `$variable/name`, or `~/otherwise/name` without it, made with its missing parents for this user alone. */
inline std::string private_folder(const char* variable, const char* otherwise, const char* name) {
  const char* base = std::getenv(variable);
  const char* home = std::getenv("HOME");
  std::filesystem::path folder;
  if (base != nullptr && *base == '/') {
    folder = std::filesystem::path(base) / name;
  } else if (home != nullptr && *home == '/') {
    folder = std::filesystem::path(home) / otherwise / name;
  } else {
    throw std::runtime_error(std::string("set HOME or ") + variable + " to an absolute path");
  }
  folder = folder.lexically_normal();
  std::filesystem::path made;
  for (const auto& part : folder) {
    made /= part;
    std::error_code ignored;
    if (::mkdir(made.c_str(), 0700) != 0 && !std::filesystem::is_directory(made, ignored)) {
      throw std::runtime_error("the folder " + made.string() + " could not be made");
    }
  }
  struct stat found{};
  if (::stat(folder.c_str(), &found) != 0 || found.st_uid != ::geteuid() || (found.st_mode & 022) != 0) {
    throw std::runtime_error("the folder " + folder.string() + " is not yours alone to write to");
  }
  return folder.string();
}

/** @brief Held by one run at a time; the file stays. @throws std::runtime_error at once if another run holds it. */
class RunLock {
public:
  explicit RunLock(const std::string& name) {
    const auto path = private_folder("XDG_STATE_HOME", ".local/state", "pyatl") + "/" + name + ".lock";
    file_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (file_ < 0 || ::flock(file_, LOCK_EX | LOCK_NB) != 0) {
      const int why = errno;
      if (file_ >= 0) {
        ::close(file_);
      }
      throw std::runtime_error(
        why == EWOULDBLOCK ?
          "another pyatl run trades at " + name :
          "the lock " + path + " could not be taken: " + std::strerror(why)
      );
    }
  }

  RunLock(const RunLock&) = delete;
  RunLock& operator=(const RunLock&) = delete;

  ~RunLock() {
    ::close(file_);
  }

private:
  int file_;
};

/**
 * @brief The run's only way to place or cancel.
 *
 * An order is the run's own while the broker's acknowledgement of its reference to this process lasts: for the process
 * where references are unique, else for the market day on which it was sent and acknowledged; two listed rows under one
 * reference are neither's. Nothing passes once a stop is requested, and nothing is placed on a symbol where another order
 * rests, or after a refused cancel there, until a listing clears it.
 */
template <class Session, class Clock>
class Gate {
public:
  using Caps = typename Session::Caps;
  using BrokerTag = typename Session::BrokerTag;
  using Traits = typename Session::Traits;
  using Ref = typename Session::Ref;
  static_assert(Caps::has_working_orders, "the gate holds symbols from the broker's working orders");

  Gate(Session& session, RunFacts facts, const Clock& clock, const atl::runner::StopSource& stop, Failure& failure)
  : session_(&session), facts_(facts), clock_(&clock), stop_(&stop), failure_(&failure) {}

  auto place(atl::OrderRequest order) {
    using Answer = decltype(session_->place(order));
    if (stopping()) {
      return Answer(refusal(NOT_SENT));
    }
    // The runner places a target's order even when the cancel before it was refused.
    if (std::find(held_.begin(), held_.end(), order.instrument_) != held_.end()) {
      return Answer(refusal("not sent: another order rests on this symbol, or one could not be cancelled"));
    }
    const auto asked = today();
    auto answer = session_->place(std::move(order));
    if (answer && !answer.value().ref_.primary_.empty() && (facts_.unique_references || asked == today())) {
      acknowledged_.emplace_back(answer.value().ref_, asked);
    }
    return answer;
  }

  auto cancel(const Ref& ref, const atl::AmendInstruction& instruction) {
    using Answer = decltype(session_->cancel(ref, instruction));
    if (stopping()) {
      return Answer(refusal(NOT_SENT));
    }
    auto answer = owns(ref) ?
      session_->cancel(ref, instruction) :
      Answer(refusal("not sent: the order is not this run's own; cancel it yourself"));
    for (const auto& [listed, instrument] : listed_) {
      if (!answer && listed == ref) {
        held_.push_back(instrument);
      }
    }
    return answer;
  }

  /** @brief Whether the run may cancel the order, checked now. */
  bool owns(const Ref& ref) const {
    const auto rows = std::count_if(listed_.begin(), listed_.end(), [&ref](const auto& row) {
      return row.first == ref;
    });
    const auto day = today();
    return rows <= 1 && std::any_of(acknowledged_.begin(), acknowledged_.end(), [&](const auto& ack) {
      return ack.first == ref && (facts_.unique_references || ack.second == day);
    });
  }

  /** @brief The latest successful listing: each order's reference and instrument. */
  const std::vector<std::pair<Ref, atl::InstrumentId>>& listed() const noexcept {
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
      listed_.clear();
      held_.clear();
      for (const auto& row : answer.value().orders_) {
        listed_.emplace_back(row.ref_, row.order_.instrument_);
      }
      for (const auto& [ref, instrument] : listed_) {
        if (!owns(ref)) {
          held_.push_back(instrument);
        }
      }
    }
    return answer;
  }

private:
  bool stopping() {
    if (!stop_->requested()) {
      failure_->check_signals();
    }
    return stop_->requested();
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
  Failure* failure_;
  std::vector<std::pair<Ref, long long>> acknowledged_; // with the market day it was sent on
  std::vector<std::pair<Ref, atl::InstrumentId>> listed_;
  std::vector<atl::InstrumentId> held_; // no placement on these until the next listing
};

/** @brief Throws what a Python signal handler raises, before the run; takes the GIL itself. */
inline void check_signals_at_start() {
  nb::gil_scoped_acquire gil;
  if (PyErr_CheckSignals() != 0) {
    throw nb::python_error();
  }
}

/** @brief One read before the run, where a signal or a failure ends the start. */
template <class Ask>
auto read_at_start(const std::string& what, Ask ask) {
  check_signals_at_start();
  auto answer = ask();
  check_signals_at_start(); // first, so that a failed read does not hide Ctrl-C
  if (!answer) {
    const auto& error = answer.error();
    const auto text = what + " could not be read: " + error.message_;
    if (error.category_ == atl::ErrorCategory::INVALID_ARGUMENT && !error.reached_broker_) {
      throw std::invalid_argument(text);
    }
    throw std::runtime_error(text);
  }
  return std::move(answer.value());
}

inline bool trades(const std::vector<atl::InstrumentId>& universe, const atl::InstrumentId& id) {
  return std::find(universe.begin(), universe.end(), id) != universe.end();
}

/** @brief Adds the placements journaled from entry `first` on, without those the gate kept back. */
inline void add_orders(TradeResult& out, const atl::runner::JournalReplay& replay, std::size_t first) {
  using Outcome = atl::runner::JournalOutcome;
  struct Row {
    const atl::runner::JournalEntry* asked;
    std::string order_id;
    const char* status{"unknown"}; // none: never sent
  };
  std::vector<Row> rows;
  std::unordered_map<std::string, std::size_t> by_id;
  for (std::size_t i = first; i < replay.entries_.size(); ++i) {
    const auto& entry = replay.entries_[i];
    if (entry.action_ != atl::runner::JournalAction::PLACE) {
      continue;
    }
    if (entry.outcome_ == Outcome::PENDING) {
      by_id[entry.id_] = rows.size();
      rows.push_back({&entry, {}});
      continue;
    }
    const auto found = by_id.find(entry.id_);
    if (found == by_id.end()) {
      continue;
    }
    auto& row = rows[found->second];
    if (entry.outcome_ == Outcome::REJECTED) {
      row.status = entry.detail_ == NOT_SENT ? nullptr : "rejected";
    } else if (atl::runner::journal_outcome_names_order(entry.outcome_) && !entry.order_id_.empty()) {
      row.status = "accepted";
      row.order_id = entry.order_id_;
    }
  }
  for (auto& row : rows) {
    if (row.status == nullptr) {
      continue;
    }
    out.order_time.push_back(to_ns(row.asked->recorded_at_));
    out.order_symbol.push_back(row.asked->instrument_.symbol_);
    out.order_side.emplace_back(side_text(row.asked->side_));
    out.order_id.push_back(std::move(row.order_id));
    out.order_quantity.push_back(to_double(row.asked->quantity_));
    out.order_status.emplace_back(row.status);
  }
}

/** @brief Fills in what the account, the journal and the broker's order list show after a run; the list comes last. */
template <class Runner, class Gate>
void describe_end(
  TradeResult& out, const Runner& runner, const atl::runner::JournalReplay& replay, std::size_t earlier, Gate& gate,
  const atl::live::RunSettings& settings
) {
  // Once the journal cannot be written, it may lack the number of an order the broker named.
  const bool halted = runner.local_failure().has_value();
  for (const auto& owed : runner.obligations()) {
    if (halted || atl::runner::obligation_is_unaccounted(owed.state_)) {
      out.unresolved.push_back({owed.journal_id_, owed.instrument_.symbol_, side_text(owed.side_), owed.quantity_});
    }
  }
  add_orders(out, replay, earlier);
  const auto& portfolio = runner.context().portfolio();
  if (settings.limits_.run_budget_) {
    if (const auto cash = runner.run_cash()) {
      out.cash = to_double(cash->amount_);
    }
  } else if (const auto cash = portfolio.buying_power_in(settings.currency_)) {
    out.cash = to_double(*cash);
  }
  if (portfolio.as_of_ != TimePoint{}) {
    out.positions.emplace();
    for (const auto& id : settings.universe_) {
      const auto held = portfolio.net_quantity_of(id);
      if (!held || held->coefficient() != 0) {
        out.positions->emplace_back(id.symbol_, held ? to_double(*held) : NAN);
      }
    }
  }
  const auto listed = gate.working_orders();
  if (!listed) {
    return;
  }
  out.open_orders.emplace();
  for (const auto& row : listed.value().orders_) {
    const auto& order = row.order_;
    if (trades(settings.universe_, order.instrument_)) {
      const auto time = order.ordered_at_ ? std::optional(to_ns(*order.ordered_at_)) : std::nullopt;
      out.open_orders->push_back(
        {time, order.instrument_.symbol_, side_text(order.side_), row.ref_.primary_, order.quantity_, order.price_,
          gate.owns(row.ref_)}
      );
    }
  }
}

/** @brief What a run left at the broker, for an exception's message or note. */
inline std::string left_text(const TradeResult& result, const std::string& journal) {
  std::string own, others, unresolved;
  const auto add = [](std::string& list, const auto& order, const std::string& id) {
    list += (list.empty() ? "" : ", ") + order.side + " " + order.quantity.str() + " " + order.symbol + " (" + id + ")";
  };
  for (const auto& order : result.open_orders.value_or(std::vector<OpenOrder>{})) {
    add(order.own ? own : others, order, order.order_id);
  }
  for (const auto& order : result.unresolved) {
    add(unresolved, order, "journal id " + order.journal_id);
  }
  std::string text = !result.open_orders ?
    "The open orders could not be read; look at the broker's list. " :
    result.open_orders->empty() ?
    "No order is open on its symbols. " :
    "";
  if (!own.empty()) {
    text += "Open orders: " + own + ". ";
  }
  if (!others.empty()) {
    text += "Open orders to cancel by hand: " + others + ". ";
  }
  if (!unresolved.empty()) {
    text += "Not accounted for: " + unresolved +
      "; check them against the broker's orders and holdings, then start again on this journal. ";
  }
  return text + "Journal: " + journal;
}

/**
 * @brief Trades at `session` until a stop, leaving the resting orders. **This places orders.**
 *
 * Call it with the GIL held, on the main thread; the run releases it.
 * @param market Where bars, reference data and the calendar are read; may be `session`.
 * @param scope The broker, environment and account the journal belongs to.
 * @param settings Its `bar_count_` and `opening_` are set here.
 * @param warmup How many finished bars the strategy sees before the first it may trade on.
 * @param clock_of Called with the run's `StopSource&` and `Failure&`, returns its clock.
 */
template <class Session, class Market, class ClockOf>
TradeResult run_steps(
  nb::handle strategy, Session& session, Market& market, const std::string& journal_path, const std::string& scope,
  atl::live::RunSettings settings, int warmup, RunFacts facts, const std::optional<std::string>& limit_offset,
  ClockOf clock_of
) {
  if (warmup < 0) {
    throw std::invalid_argument("warmup is 0 or more");
  }
  // One row may be unfinished, and one may be the first to trade.
  settings.bar_count_ = std::max(warmup, 1) + 2;
  TargetPricing pricing(limit_offset);
  std::unordered_map<std::string, atl::InstrumentId> ids;
  for (const auto& id : settings.universe_) {
    ids.emplace(id.symbol_, id);
  }
  Handlers handlers(strategy, ids, settings.currency_);
  atl::runner::StopSource stop;
  Failure failure(stop, atl::runner::StopIntent::QUIESCE);
  auto clock = clock_of(stop, failure);

  atl::runner::FileJournal journal(journal_path, scope);
  if (!journal.open()) {
    throw std::invalid_argument(journal.rejection());
  }
  // Read under the journal's lock: a run whose ledger it holds goes on with its own balance.
  const auto& entries = journal.replay().entries_;
  if (settings.limits_.run_budget_) {
    settings.opening_.emplace().resume_ = std::any_of(entries.begin(), entries.end(), [](const auto& entry) {
      return entry.action_ == atl::runner::JournalAction::LEDGER;
    });
  }
  const TimePoint first_trading_end = clock.now() + TimePoint::duration{1};
  const auto earlier = entries.size();
  Gate<Session, decltype(clock)> gate(session, facts, clock, stop, failure);

  TradeResult out;
  std::string problem;
  const auto run_with = [&](auto adapter) {
    atl::live::LiveRun<decltype(adapter), decltype(gate), Market, atl::runner::FileJournal, decltype(clock)> run(
      gate, market, journal, std::move(adapter), settings, clock
    );
    if (!run.recover()) {
      throw std::runtime_error(ending_text(run.take_result()));
    }
    for (const auto& id : settings.universe_) {
      auto reference = read_at_start(id.symbol_, [&] {
        return market.instrument(id);
      });
      if (!run.set_reference(id, std::move(reference))) {
        throw std::runtime_error(ending_text(run.take_result()));
      }
      const auto series = read_at_start("the bars of " + id.symbol_, [&] {
        atl::BarQuery query;
        query.instrument_ = id;
        query.interval_ = settings.interval_;
        query.count_ = settings.bar_count_;
        return market.bars(query);
      });
      const auto finished = std::count_if(series.bars_.begin(), series.bars_.end(), [&](const atl::Bar& bar) {
        return atl::strategy::bar_period_end(bar, series.interval_, series.stamp_) < first_trading_end;
      });
      if (finished < warmup) {
        throw std::invalid_argument(
          "the broker gave " + std::to_string(finished) + " finished bars of " + id.symbol_ + ", fewer than warmup"
        );
      }
    }
    auto source = run.source();
    auto& runner = run.bound_runner();
    runner.set_observed_at(clock.now());
    check_signals_at_start();
    (void)source.read_order_list(runner);
    check_signals_at_start();
    if (const auto& error = source.last_error()) {
      throw std::runtime_error("the broker's orders could not be read: " + error->message_);
    }
    if (const auto halted = runner.local_failure()) {
      throw std::runtime_error(*halted);
    }
    for (const auto& [ref, instrument] : gate.listed()) {
      if (trades(settings.universe_, instrument)) {
        throw std::runtime_error(
          "an order rests on " + instrument.symbol_ + " (order id " + ref.primary_ + "): cancel it, then start again"
        );
      }
    }

    failure.watch([&runner] {
      return runner.local_failure().has_value();
    });
    auto loop = run.loop(source);
    try {
      const auto& report = run.run(loop, stop);
      out.refused = refused_in(report) + pricing.refused();
      if (!run.ending()) {
        const auto& error = source.last_error();
        problem = ending_text(run.take_result()) + (error ? " (last read error: " + error->message_ + ")" : "");
      } else if (report.stopped_by_ != atl::runner::StopIntent::QUIESCE) {
        problem = "the loop ended without a stop";
      } else {
        run.close();
        out.ending = "stopped";
      }
    } catch (const std::exception& error) {
      problem = error.what();
    }
    try {
      describe_end(out, runner, journal.replay(), earlier, gate, settings);
    } catch (const std::exception& error) {
      problem += (problem.empty() ? "" : "; ") + std::string("its end could not be read: ") + error.what();
    }
    // A second Ctrl-C is the same stop, and must not replace the result.
    failure.check_signals();
  };
  {
    nb::gil_scoped_release released;
    if (handlers.takes_bar()) {
      run_with(LiveOnBar{{PyOnBar{{&handlers}}, &failure, &pricing, first_trading_end, false}});
    } else {
      run_with(LiveOnBars{{PyOnBars{{&handlers}}, &failure, &pricing, first_trading_end, false}});
    }
  }
  if (!problem.empty()) {
    problem = "The run did not end cleanly: " + problem + ". ";
  }
  if (failure.raised()) {
    failure.raise(problem + left_text(out, journal_path));
  }
  if (!problem.empty()) {
    throw std::runtime_error(problem + left_text(out, journal_path));
  }
  return out;
}

} // namespace pyatl
