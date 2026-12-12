// The library's fill model from the settings, for a replay and for the mock market.
#pragma once

#include <pyatl/series.hpp>

#include <algotradelib/backtest>

#include <stdexcept>
#include <string>

namespace pyatl {

/** The library's market-price preset named by `Settings::fill`. */
inline atl::backtest::MarketPrice parse_fill(const std::string& text) {
  if (text == "next-open") {
    return atl::backtest::MarketPrice::NEXT_OPEN;
  }
  if (text == "decision-close") {
    return atl::backtest::MarketPrice::DECISION_CLOSE;
  }
  if (text == "next-close") {
    return atl::backtest::MarketPrice::NEXT_CLOSE;
  }
  throw std::invalid_argument("unknown fill '" + text + "' (next-open, decision-close, next-close)");
}

inline atl::backtest::NextBarFillModel fill_model_of(const Settings& settings) {
  return atl::backtest::NextBarFillModel(
    atl::backtest::CommissionModel::of(
      atl::Decimal64::parse(settings.commission), atl::Decimal64::parse(settings.min_commission)
    ),
    atl::backtest::SlippageModel::of_ticks(settings.slippage_ticks)
  )
    .with_sell_tax(atl::backtest::SellTax{atl::Decimal64::parse(settings.sell_tax), market::country})
    .with_market_price(parse_fill(settings.fill));
}

} // namespace pyatl
