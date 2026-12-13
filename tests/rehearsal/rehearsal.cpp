// The run at a broker, rehearsed on the mock broker; built by test_brokers.py.
#include "result.hpp"

#include <pyatl/live.hpp>
#include <pyatl/steps.hpp>

#include <nanobind/stl/optional.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/tuple.h>
#include <nanobind/stl/vector.h>

#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace pyatl {
namespace {

/** The mock broker's session: "refused cancel" refuses the first cancel, "hand order" places a buy of 2 beside the run. */
class Faulty : public atl::BlockingSession<atl::mock::MockClient> {
public:
  Faulty(atl::mock::Market& market, std::string fault)
  : BlockingSession(std::make_shared<atl::mock::MockClient>(market), atl::mock::MockAccount{}),
    fault_(std::move(fault)) {
    atl::BrokerError refused;
    refused.category_ = atl::ErrorCategory::HTTP;
    refused.http_status_ = 400;
    if (fault_ == "refused cancel") {
      client().fail_next(atl::mock::Call::CANCEL, refused);
    }
  }

  auto working_orders() {
    if (fault_ == "hand order" && ++lists_ == 2) {
      atl::OrderRequest order;
      order.instrument_ = atl::InstrumentId{atl::Country::KR, atl::Venue::COMBINED, "005930"};
      order.type_ = atl::OrderType::LIMIT;
      order.price_ = atl::Decimal64(1, 0);
      order.quantity_ = atl::Decimal64(2, 0);
      (void)BlockingSession::place(order);
    }
    return BlockingSession::working_orders();
  }

private:
  std::string fault_;
  int lists_{0};
};

/** Runs each (strategy, journal, fault) in turn on one mock market, targets 5% off the close; the day starts at hour 4. */
nb::list rehearse(
  const std::vector<std::tuple<nb::object, std::string, std::string>>& runs, const std::vector<Series>& data,
  bool unique_references, std::optional<std::string> cash
) {
  atl::live::RunSettings run;
  std::vector<atl::BarSeries> bars;
  std::vector<atl::Instrument> instruments;
  for (const auto& series : data) {
    instruments.push_back(market::reference_of(series.symbol));
    instruments.back().price_rule_.bands_ = {{atl::Decimal64(0, 0), atl::Decimal64(1, 2)}};
    run.universe_.push_back(instruments.back().id_);
    bars.emplace_back();
    bars.back().instrument_ = instruments.back().id_;
    bars.back().interval_ = series.interval;
    bars.back().stamp_ = series.stamp;
    bars.back().currency_ = market::currency();
    bars.back().bars_ = series.bars;
  }
  BrokerRun asked;
  asked.cash = std::move(cash);
  run.limits_ = limits_of(asked, !asked.cash, market::currency());
  run.schedule_.tick_ = MARKET_STEP;
  for (
    auto* every :
    {&run.schedule_.bars_, &run.schedule_.holdings_, &run.schedule_.working_orders_, &run.schedule_.buying_power_}
  ) {
    *every = MARKET_STEP;
  }
  run.interval_ = data.front().interval;
  run.window_ =
    atl::live::session_window(atl::BrokerMarket{atl::Country::KR, atl::Venue::COMBINED, atl::Venue::KRX, "KRW"});

  atl::mock::MarketSettings settings;
  settings.cash_ = atl::Money{atl::Decimal64(1'000'000, 0), market::currency()};
  settings.start_ = data.front().ends[1];
  settings.session_ = run.window_;
  atl::mock::Market mock(std::move(bars), settings, std::move(instruments));
  nb::list out;
  for (const auto& [strategy, journal, fault] : runs) {
    Faulty session(mock, fault);
    const auto clock_of = [&](const atl::runner::StopSource&, Failure& failure) {
      return TradeClock(mock, data.front().ends.back(), failure);
    };
    out.append(to_dict(run_steps(
      strategy, session, session, journal, "mock:rehearsal", run, 1, {unique_references, std::chrono::hours(-4)},
      "0.05", clock_of
    )));
  }
  return out;
}

} // namespace
} // namespace pyatl

NB_MODULE(rehearsal, m) {
  m.def("rehearse", &pyatl::rehearse);
}
