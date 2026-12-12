// A Python strategy through the library's live run, on the mock broker.
#pragma once

#include <pyatl/adapters.hpp>
#include <pyatl/fills.hpp>
#include <pyatl/series.hpp>

#include <algotradelib/live>
#include <algotradelib/mock>

#include <nanobind/nanobind.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace pyatl {

namespace nb = nanobind;

/** How far each wait moves the mock market, and how often the loop reads it. */
inline constexpr std::chrono::minutes MARKET_STEP{15};

/** How long after its last bar a run may take to withdraw and account for its orders, in market time. */
inline constexpr std::chrono::hours SETTLE_WITHIN{24};

/** How often a wait looks for Ctrl-C, in real time. */
inline constexpr std::chrono::milliseconds INTERRUPT_EVERY{100};

/** What a run left, in plain types for the Python side. */
struct TradeResult {
  std::string ending;
  std::vector<std::int64_t> order_time, fill_time;
  std::vector<std::string> order_symbol, order_side, order_id, order_status;
  std::vector<std::string> fill_symbol, fill_side, fill_order_id;
  std::vector<double> order_quantity, fill_quantity, fill_price, fill_commission, fill_tax;
  std::size_t refused{0};
  double cash{0};
  std::vector<std::pair<std::string, double>> positions;
};

/** The first Python exception of a run. Use and destroy it with the GIL held, except `raised`. */
class Failure {
public:
  explicit Failure(atl::runner::StopSource& stop) : stop_(&stop) {}

  bool raised() const noexcept {
    return error_.has_value();
  }

  void keep(nb::python_error&& error) {
    error_.emplace(std::move(error));
    stop_->request(atl::runner::StopIntent::WITHDRAW);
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
  atl::runner::StopSource* stop_;
  std::optional<nb::python_error> error_;
};

/** The account as a handler reads it; live, the library states buying power and leaves `cash_in` empty. */
template <class Portfolio>
struct LiveAccount {
  const Portfolio& portfolio;

  std::optional<atl::Decimal64> net_quantity_of(const atl::InstrumentId& id) const {
    return portfolio.net_quantity_of(id);
  }

  std::optional<atl::Decimal64> cash_in(const atl::Currency& currency) const {
    return portfolio.buying_power_in(currency);
  }
};

/** The library's context, holding a handler's targets and orders back until the handler has returned. */
template <class Ctx>
struct DeferredContext {
  Ctx& ctx;
  std::vector<std::variant<atl::strategy::TargetPosition, atl::strategy::OrderIntent>> stated; // in call order

  void submit(atl::strategy::TargetPosition target) {
    stated.emplace_back(std::move(target));
  }

  void submit(atl::strategy::OrderIntent intent) {
    stated.emplace_back(std::move(intent));
  }

  auto portfolio() const {
    return LiveAccount<std::decay_t<decltype(ctx.portfolio())>>{ctx.portfolio()};
  }

  auto now() const {
    return ctx.now();
  }
};

/** `Adapter` in a live run: takes the GIL for each call, and calls nothing once the run has failed. */
template <class Adapter>
struct LiveLifecycle {
  static constexpr bool reads_bar_history = false;

  Adapter adapter;
  Failure* failure;
  TimePoint first_trading_end;

  template <class Ctx>
  void on_start(Ctx& ctx) {
    call(ctx, [&](auto& deferred) {
      adapter.on_start(deferred);
    });
  }

  template <class Ctx>
  void on_stop(Ctx& ctx) {
    call(ctx, [&](auto& deferred) {
      adapter.on_stop(deferred);
    });
  }

protected:
  template <class Ctx, class Handler>
  void call(Ctx& ctx, Handler handler, bool sends = true) {
    if (failure->raised()) {
      return;
    }
    nb::gil_scoped_acquire gil;
    DeferredContext<Ctx> deferred{ctx, {}};
    try {
      handler(deferred);
    } catch (nb::python_error& error) {
      failure->keep(std::move(error));
      return;
    }
    if (!sends) {
      return;
    }
    for (auto& instruction : deferred.stated) {
      std::visit(
        [&ctx](auto& one) {
          ctx.submit(std::move(one));
        },
        instruction
      );
    }
  }
};

struct LiveOnBar : LiveLifecycle<PyOnBar> {
  template <class Ctx>
  void on_bar(Ctx& ctx, const atl::strategy::BarEvent& event) {
    const auto handler = [&](auto& deferred) {
      adapter.on_bar(deferred, event);
    };
    call(ctx, handler, first_trading_end <= event.period_end_);
  }
};

struct LiveOnBars : LiveLifecycle<PyOnBars> {
  template <class Ctx>
  void on_bars(Ctx& ctx, const atl::strategy::BarSlice& slice) {
    const auto handler = [&](auto& deferred) {
      adapter.on_bars(deferred, slice);
    };
    call(ctx, handler, first_trading_end <= slice.period_end_);
  }
};

/** The mock market's clock, which withdraws the run after its last bar and on Ctrl-C. */
class TradeClock : public atl::mock::MarketClock {
public:
  TradeClock(atl::mock::Market& market, TimePoint last_bar, atl::runner::StopSource& stop, Failure& failure)
  : MarketClock(market), last_bar_(last_bar), stop_(&stop), failure_(&failure) {}

  void wait_for(std::chrono::nanoseconds duration) {
    const auto left = last_bar_ + SETTLE_WITHIN - now();
    if (left <= left.zero()) {
      throw std::runtime_error("its orders were not accounted for within a day of the last bar");
    }
    MarketClock::wait_for(std::min<std::chrono::nanoseconds>(duration, left));
    if (last_bar_ + MARKET_STEP <= now()) {
      stop_->request(atl::runner::StopIntent::WITHDRAW);
    }
    check_interrupt();
  }

private:
  void check_interrupt() {
    const auto real = std::chrono::steady_clock::now();
    if (failure_->raised() || real - checked_ < INTERRUPT_EVERY) {
      return;
    }
    checked_ = real;
    nb::gil_scoped_acquire gil;
    if (PyErr_CheckSignals() != 0) {
      failure_->keep(nb::python_error());
    }
  }

  TimePoint last_bar_;
  atl::runner::StopSource* stop_;
  Failure* failure_;
  std::chrono::steady_clock::time_point checked_{std::chrono::steady_clock::now()};
};

/** How a run ended, for a person. */
inline std::string ending_text(const atl::live::RunResult& result) {
  using End = atl::live::RunEnd;
  const auto name = [&]() -> std::string {
    switch (result.end_) {
      case End::CLEAN:
        return "clean";
      case End::RECOVERY_HALTED:
        return "the journal could not be used";
      case End::REFERENCE_UNREADABLE:
        return "an instrument could not be read";
      case End::LOCAL_FAILURE:
        return "the run halted itself, usually because its journal could not be written";
      case End::LOOP_ABANDONED:
        return "the broker's reads kept failing";
      case End::CLOSING_INCOMPLETE:
        return "not every order could be withdrawn";
      case End::OWED_ORDER:
      case End::OWED_AT_END:
        return "an order is not accounted for";
      default:
        return "the run did not finish";
    }
  }();
  return result.detail_.empty() ? name : name + ": " + result.detail_;
}

inline const char* order_status_text(atl::OrderStatus status) {
  switch (status) {
    case atl::OrderStatus::FILLED:
      return "filled";
    case atl::OrderStatus::CANCELED:
      return "canceled";
    default:
      return "open";
  }
}

inline TradeResult trade_result_of(const atl::mock::Market& market, std::string ending, std::size_t refused) {
  TradeResult out;
  out.ending = std::move(ending);
  out.refused = refused;
  for (const auto& order : market.order_history({}).orders_) {
    const std::string side = order.side_ == atl::OrderSide::BUY ? "buy" : "sell";
    out.order_time.push_back(to_ns(*order.ordered_at_));
    out.order_symbol.push_back(order.instrument_.symbol_);
    out.order_side.push_back(side);
    out.order_id.push_back(order.order_id_);
    out.order_quantity.push_back(to_double(order.quantity_));
    out.order_status.emplace_back(order_status_text(order.status_));
    if (order.status_ != atl::OrderStatus::FILLED) {
      continue;
    }
    const auto& fill = order.execution_;
    out.fill_time.push_back(to_ns(*fill.filled_at_));
    out.fill_symbol.push_back(order.instrument_.symbol_);
    out.fill_side.push_back(side);
    out.fill_order_id.push_back(order.order_id_);
    out.fill_quantity.push_back(to_double(fill.filled_quantity_));
    out.fill_price.push_back(to_double(*fill.average_filled_price_));
    out.fill_commission.push_back(to_double(fill.commission_->amount_));
    out.fill_tax.push_back(to_double(fill.tax_->amount_));
  }
  out.cash = to_double(market.cash().amount_);
  const auto holdings = market.holdings();
  if (!holdings) {
    throw std::runtime_error("the final positions could not be read: " + holdings.error().message_);
  }
  for (const auto& row : holdings.value().positions_) {
    out.positions.emplace_back(row.instrument_.symbol_, to_double(row.quantity_));
  }
  return out;
}

/** Trades daily bars on a new mock market until they end. Call it with the GIL held; the run releases it. */
inline TradeResult trade(
  nb::handle strategy, const std::vector<Series>& data, const Settings& settings, int warmup,
  const std::string& journal_path
) {
  std::unordered_map<std::string, atl::InstrumentId> ids;
  std::vector<atl::BarSeries> bars;
  std::vector<atl::Instrument> instruments;
  std::vector<TimePoint> ends;
  atl::live::RunSettings run;
  for (const auto& series : data) {
    const auto id = market::instrument_of(series.symbol);
    ids.emplace(series.symbol, id);
    run.universe_.push_back(id);
    instruments.push_back(market::reference_of(series.symbol));
    ends.insert(ends.end(), series.ends.begin(), series.ends.end());
    atl::BarSeries listed;
    listed.instrument_ = id;
    listed.interval_ = series.interval;
    listed.stamp_ = series.stamp;
    listed.currency_ = market::currency();
    listed.bars_ = series.bars;
    bars.push_back(std::move(listed));
  }
  std::sort(ends.begin(), ends.end());
  ends.erase(std::unique(ends.begin(), ends.end()), ends.end());
  if (warmup < 0 || ends.size() <= static_cast<std::size_t>(warmup)) {
    throw std::invalid_argument(
      "warmup is 0 or more and leaves a period to trade; the data has " + std::to_string(ends.size())
    );
  }

  Handlers handlers(strategy, ids, market::currency());
  atl::mock::MarketSettings market_settings;
  market_settings.cash_ = atl::Money{atl::Decimal64::parse(settings.cash), market::currency()};
  market_settings.start_ = ends[static_cast<std::size_t>(warmup)];
  market_settings.fills_ = fill_model_of(settings);
  atl::mock::Market mock(std::move(bars), market_settings, std::move(instruments));
  atl::BlockingSession<atl::mock::MockClient> session(
    std::make_shared<atl::mock::MockClient>(mock), atl::mock::MockAccount{}
  );

  run.limits_.permitted_phases_ = std::nullopt;
  run.limits_.enforce_buying_power_ = true;
  run.schedule_.tick_ = MARKET_STEP;
  run.schedule_.bars_ = MARKET_STEP;
  run.schedule_.holdings_ = MARKET_STEP;
  run.schedule_.working_orders_ = MARKET_STEP;
  run.schedule_.buying_power_ = MARKET_STEP;
  run.bar_count_ = warmup + 1;
  run.country_ = market::country;
  run.currency_ = market::currency();

  // Opened first, so the check is made under the journal's own lock.
  atl::runner::FileJournal journal(journal_path, "mock:pyatl");
  if (!journal.open()) {
    throw std::invalid_argument(journal.rejection());
  }
  const auto& held = journal.replay();
  if (!held.entries_.empty() || !held.intact() || !journal.repaired().empty()) {
    throw std::invalid_argument("the journal at " + journal_path + " already holds a run; a mock run starts a new one");
  }

  atl::runner::StopSource stop;
  Failure failure(stop);
  std::string ending, unclean;
  std::size_t refused = 0;
  {
    nb::gil_scoped_release released;
    const auto trade_with = [&](auto adapter) {
      return atl::live::trade(
        session, session, journal, std::move(adapter), run, stop, TradeClock(mock, ends.back(), stop, failure),
        [&mock] {
          return mock.working_orders().orders_.empty();
        }
      );
    };
    try {
      const auto result = handlers.takes_bar() ?
        trade_with(LiveOnBar{{PyOnBar{{&handlers}}, &failure, market_settings.start_}}) :
        trade_with(LiveOnBars{{PyOnBars{{&handlers}}, &failure, market_settings.start_}});
      ending = ending_text(result);
      if (const auto& report = result.report_) {
        refused = report->orders_unbuildable_ + report->orders_guard_refused_ + report->orders_binding_refused_ +
          report->orders_broker_refused_ + report->stop_handler_refused_;
      }
      if (result.end_ != atl::live::RunEnd::CLEAN) {
        unclean = ending;
      }
    } catch (const std::exception& error) {
      unclean = error.what();
    } catch (...) {
      unclean = "an unknown error";
    }
  }
  if (!unclean.empty()) {
    unclean = "the mock run did not end cleanly: " + unclean + " (journal: " + journal_path + ")";
  }
  if (failure.raised()) {
    failure.raise(unclean);
  }
  if (!unclean.empty()) {
    throw std::runtime_error(unclean);
  }
  return trade_result_of(mock, std::move(ending), refused);
}

} // namespace pyatl
