#include "result.hpp"

#include <pyatl/live.hpp>
#include <pyatl/python_broker.hpp>

#include <nanobind/stl/optional.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/tuple.h>
#include <nanobind/stl/vector.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pyatl {
namespace {

/**
 * The mock broker's session, with faults named in `fault`: "refused cancel" refuses the first cancel; "hand order"
 * places a buy of 2 on the first symbol beside the run, "outside" one of 20 on the last; "duplicate" lists the first
 * order twice; "unfinished" lists the bar in progress as the newest row, as a broker does; "late" moves the market an
 * hour at the first reference read; "refused reference" refuses that read for the broker's rate;
 * "ctrl-c" presses it during each place.
 */
class Faulty : public atl::BlockingSession<atl::mock::MockClient> {
public:
  Faulty(
    atl::mock::Market& market, std::string fault, atl::InstrumentId first, atl::InstrumentId last,
    const std::vector<atl::BarSeries>* all = nullptr
  )
  : BlockingSession(std::make_shared<atl::mock::MockClient>(market), atl::mock::MockAccount{}),
    fault(std::move(fault)),
    market_(&market),
    all_(all),
    first_(std::move(first)),
    last_(std::move(last)) {
    if (has("refused cancel")) {
      refuse_next_cancel();
    }
    if (has("refused reference")) {
      atl::BrokerError refused;
      refused.category_ = atl::ErrorCategory::RATE_LIMIT;
      client().fail_next(atl::mock::Call::INSTRUMENT, refused);
    }
  }

  void refuse_next_cancel() {
    atl::BrokerError refused;
    refused.category_ = atl::ErrorCategory::HTTP;
    refused.http_status_ = 400;
    client().fail_next(atl::mock::Call::CANCEL, refused);
  }

  auto place(const atl::OrderRequest& order) {
    auto answer = BlockingSession::place(order);
    if (has("ctrl-c")) {
      PyErr_SetInterrupt();
    }
    return answer;
  }

  auto working_orders() {
    if ((has("hand order") || has("outside")) && ++lists_ == 2) {
      atl::OrderRequest order;
      order.instrument_ = has("outside") ? last_ : first_;
      order.type_ = atl::OrderType::LIMIT;
      order.price_ = atl::Decimal64(has("outside") ? 50 : 1, 0);
      order.quantity_ = atl::Decimal64(has("outside") ? 20 : 2, 0);
      (void)BlockingSession::place(order);
    }
    auto answer = BlockingSession::working_orders();
    if (has("duplicate") && answer && !answer.value().orders_.empty()) {
      answer.value().orders_.push_back(answer.value().orders_.front());
    }
    return answer;
  }

  auto instrument(const atl::InstrumentId& id) {
    if (has("late") && !late_) {
      late_ = true;
      market_->advance_to(market_->now() + std::chrono::hours(1));
    }
    return BlockingSession::instrument(id);
  }

  auto bars(const atl::BarQuery& query) {
    auto answer = BlockingSession::bars(query);
    if (has("unfinished") && answer && all_ != nullptr) {
      auto& rows = answer.value().bars_;
      for (const auto& series : *all_) {
        for (const auto& bar : series.bars_) {
          if (
            series.instrument_ == query.instrument_ && bar.timestamp_ <= market_->now() &&
            (rows.empty() || rows.back().timestamp_ < bar.timestamp_)
          ) {
            rows.push_back(bar);
          }
        }
      }
      rows.erase(rows.begin(), rows.end() - std::min<std::ptrdiff_t>(rows.size(), query.count_));
    }
    return answer;
  }

  std::string fault;

private:
  bool has(const char* word) const {
    return fault.find(word) != std::string::npos;
  }

  atl::mock::Market* market_;
  const std::vector<atl::BarSeries>* all_;
  atl::InstrumentId first_, last_;
  int lists_{0};
  bool late_{false};
};

/** The mock market's clock, where Ctrl-C arrives in the first wait. */
class CtrlC : public TradeClock<LiveRun> {
public:
  CtrlC(atl::mock::Market& market, TimePoint last_bar, LiveRun& run, bool& pressed)
  : TradeClock(market, last_bar, run), run_(&run), pressed_(&pressed) {}

  void wait_for(std::chrono::nanoseconds duration) {
    TradeClock::wait_for(duration);
    if (!std::exchange(*pressed_, true)) {
      PyErr_SetInterrupt();
      run_->check_signals();
    }
  }

private:
  LiveRun* run_;
  bool* pressed_;
};

/** `run_steps` of a strategy held back; `clock_of` makes the run's clock. */
template <class Session, class ClockOf>
nb::dict steps(
  nb::handle strategy, Session& session, const std::string& journal, const atl::live::RunSettings& settings, int warmup,
  bool unique_references, const std::optional<std::string>& limit_offset, ClockOf clock_of
) {
  std::unordered_map<std::string, atl::InstrumentId> ids;
  for (const auto& id : settings.universe_) {
    ids.emplace(id.symbol_, id);
  }
  Handlers handlers(strategy, std::move(ids), settings.currency_);
  LiveRun run(true);
  return to_dict(hold_back<PyOnBar, PyOnBars>(handlers, run, limit_offset, [&](auto held) {
    atl::live::StartBudget budget;
    return run_steps(
      std::move(held), run, session, session, journal, "mock:rehearsal", settings, warmup,
      {unique_references, std::chrono::hours(-4)}, clock_of(run), budget, budget
    );
  }));
}

/** Hourly bars from the second on, on a grid of 0.01 but the second symbol's, which is free; the run trades the first two. */
struct Rehearsal {
  explicit Rehearsal(
    const std::vector<Series>& data, const std::optional<std::string>& cash = {},
    const std::optional<std::string>& exposure = {}, std::size_t start = 1
  ) {
    std::vector<atl::BarSeries> bars;
    std::vector<atl::Instrument> instruments;
    Settings korean;
    korean.market_ = "kr";
    for (const auto& series : data) {
      instruments.push_back(instrument_of(korean, series.symbol_));
      instruments.back().price_rule_.bands_ = {{atl::Decimal64(0, 0), atl::Decimal64(1, 2)}};
      if (run.universe_.size() == 1) {
        instruments.back().price_rule_.kind_ = atl::PriceRule::Kind::UNCONSTRAINED;
        instruments.back().price_rule_.bands_.clear();
      }
      if (run.universe_.size() < 2) {
        run.universe_.push_back(instruments.back().id_);
      }
      bars.emplace_back();
      bars.back().instrument_ = instruments.back().id_;
      bars.back().interval_ = series.interval_;
      bars.back().stamp_ = series.stamp_;
      bars.back().currency_ = currency_of(korean);
      bars.back().bars_ = series.bars_;
    }
    BrokerRun asked;
    for (const auto& [name, value] : {std::pair{"cash", cash}, std::pair{"max_gross_exposure", exposure}}) {
      if (value) {
        asked.amounts_[name] = *value;
      }
    }
    run.limits_ = limits_of(asked, !cash, currency_of(korean));
    run.schedule_.tick_ = MARKET_STEP;
    for (
      auto* every :
      {&run.schedule_.bars_, &run.schedule_.holdings_, &run.schedule_.working_orders_, &run.schedule_.buying_power_}
    ) {
      *every = MARKET_STEP;
    }
    run.interval_ = data.front().interval_;
    run.window_ =
      atl::live::session_window(atl::BrokerMarket{atl::Country::KR, atl::Venue::COMBINED, atl::Venue::KRX, "KRW"});
    atl::mock::MarketSettings settings;
    settings.cash_ = atl::Money{atl::Decimal64(1'000'000, 0), currency_of(korean)};
    settings.start_ = data.front().ends_[start];
    settings.session_ = run.window_;
    last_bar = data.front().ends_.back();
    last = instruments.back().id_;
    all = bars;
    mock = std::make_unique<atl::mock::Market>(std::move(bars), settings, std::move(instruments));
  }

  atl::live::RunSettings run;
  TimePoint last_bar;
  atl::InstrumentId last;
  std::vector<atl::BarSeries> all;
  std::unique_ptr<atl::mock::Market> mock;
};

/** Runs each (strategy, journal, fault) in turn on one market, targets 5% off the close; the day starts at hour 4. */
nb::list rehearse(
  const std::vector<std::tuple<nb::object, std::string, std::string>>& runs, const std::vector<Series>& data,
  bool unique_references, std::optional<std::string> cash, std::optional<std::string> exposure
) {
  Rehearsal market(data, cash, exposure);
  nb::list out;
  for (const auto& [strategy, journal, fault] : runs) {
    Faulty session(*market.mock, fault, market.run.universe_.front(), market.last);
    out.append(steps(strategy, session, journal, market.run, 1, unique_references, "0.05", [&](LiveRun& run) {
      return TradeClock(*market.mock, market.last_bar, run);
    }));
  }
  return out;
}

/** Runs `strategy` from the end of bar `warmup + 2`, so that more bars have ended than it warms up on. */
nb::dict first_decision(
  nb::handle strategy, const std::vector<Series>& data, int warmup, const std::string& journal, const std::string& fault
) {
  Rehearsal market(data, {}, {}, static_cast<std::size_t>(warmup) + 2);
  Faulty session(*market.mock, fault, market.run.universe_.front(), market.last, &market.all);
  return steps(strategy, session, journal, market.run, warmup, false, {}, [&](LiveRun& run) {
    return TradeClock(*market.mock, market.last_bar, run);
  });
}

/** Ctrl-C while the first reference read waits to be read again; with `owed`, the journal holds an unanswered buy. */
nb::dict interrupted(nb::handle strategy, const std::vector<Series>& data, const std::string& journal, bool owed) {
  Rehearsal market(data);
  if (owed) {
    atl::runner::FileJournal dead(journal, "mock:rehearsal");
    atl::runner::JournalEntry pending;
    pending.id_ = "dead-1";
    pending.action_ = atl::runner::JournalAction::PLACE;
    pending.outcome_ = atl::runner::JournalOutcome::PENDING;
    pending.recorded_at_ = market.mock->now();
    pending.instrument_ = market.run.universe_.front();
    pending.side_ = atl::OrderSide::BUY;
    pending.quantity_ = atl::Decimal64(1, 0);
    pending.price_ = atl::Decimal64(90, 0);
    pending.baseline_ = atl::Decimal64(0, 0);
    if (!dead.open() || !dead.append(pending)) {
      throw std::runtime_error("the journal could not be written");
    }
  }
  Faulty session(*market.mock, "refused reference", market.run.universe_.front(), market.last);
  bool pressed = false;
  return steps(strategy, session, journal, market.run, 1, false, {}, [&](LiveRun& run) {
    return CtrlC(*market.mock, market.last_bar, run, pressed);
  });
}

/** The gate's holds, each step true when it went as it should. */
std::vector<bool> gate_steps(const std::vector<Series>& data) {
  Rehearsal market(data);
  const auto a = market.run.universe_[0], b = market.run.universe_[1];
  Faulty session(*market.mock, "", a, b);
  atl::mock::MarketClock clock(*market.mock);
  LiveRun run(true);
  Gate<Faulty, atl::mock::MarketClock, LiveRun> gate(session, {false, std::chrono::hours(-4)}, clock, run);
  const auto buy = [&](const atl::InstrumentId& id) {
    atl::OrderRequest order;
    order.instrument_ = id;
    order.type_ = atl::OrderType::LIMIT;
    order.price_ = atl::Decimal64(90, 0);
    order.quantity_ = atl::Decimal64(1, 0);
    return gate.place(order);
  };
  const auto cancel = [&](const auto& ref) {
    for (const auto& row : gate.listed()) {
      if (row.ref_ == ref) {
        return gate.cancel(ref, atl::cancel_all(row));
      }
    }
    return gate.cancel(ref, {});
  };
  std::vector<bool> out;
  const auto first = buy(a).value().ref_;
  out.push_back(bool(gate.working_orders()));
  session.refuse_next_cancel();
  out.push_back(!cancel(first));
  out.push_back(!buy(a)); // before the next listing
  (void)gate.working_orders();
  out.push_back(!buy(a)); // the listing still shows it
  out.push_back(bool(cancel(first)));
  (void)gate.working_orders();
  out.push_back(bool(buy(a))); // released once a listing drops it
  const auto second = buy(b).value().ref_;
  session.refuse_next_cancel();
  out.push_back(!cancel(second)); // before any listing shows it
  out.push_back(!buy(b));
  session.fault = "duplicate";
  (void)gate.working_orders();
  const auto& twice = gate.listed().front();
  out.push_back(!gate.owns(twice.ref_) && !cancel(twice.ref_) && !buy(twice.order_.instrument_));
  return out;
}

/** `trade_python` on time that moves only when the run waits: each wait calls `broker.tick(ns)`; Ctrl-C at `stop`. */
nb::dict python_broker(
  nb::handle strategy, nb::handle broker, const BrokerRun& asked, std::int64_t start, std::int64_t stop
) {
  const auto now = std::make_shared<TimePoint>(from_ns(start));
  RunTime time;
  time.now_ = [now] {
    return *now;
  };
  time.monotonic_ = [now] {
    return std::chrono::steady_clock::time_point(
      std::chrono::duration_cast<std::chrono::steady_clock::duration>(now->time_since_epoch())
    );
  };
  time.sleep_ = [now, broker, last = from_ns(stop), pressed = false](std::chrono::nanoseconds duration) mutable {
    if (last + SETTLE_WITHIN < *now) {
      throw std::runtime_error("the run did not end within a day of Ctrl-C");
    }
    *now += std::chrono::duration_cast<TimePoint::duration>(duration);
    nb::gil_scoped_acquire gil;
    try {
      broker.attr("tick")(to_ns(*now));
    } catch (const std::exception& error) {
      throw std::runtime_error(error.what());
    }
    if (last <= *now && !std::exchange(pressed, true)) {
      PyErr_SetInterrupt();
    }
  };
  return to_dict(trade_python(strategy, broker, asked, time));
}

} // namespace
} // namespace pyatl

NB_MODULE(rehearsal, m) {
  m.def("rehearse", &pyatl::rehearse);
  m.def("gate_steps", &pyatl::gate_steps);
  m.def("first_decision", &pyatl::first_decision);
  m.def("interrupted", &pyatl::interrupted);
  m.def("python_broker", &pyatl::python_broker);
}
