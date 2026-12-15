// Trading at the library's brokers: what differs between them is asked of their traits (`BrokerSetup`, `BrokerCaps`).
#pragma once

#include <pyatl/steps.hpp>

#include <algotradelib/builtin_brokers>
#include <algotradelib/krx>
#include <algotradelib/live>
#include <algotradelib/network>

#include <nanobind/nanobind.h>
#include <nanobind/stl/optional.h>
#include <nanobind/stl/string.h>
#include <boost/asio/ssl/context.hpp>
#include <boost/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace pyatl {

template <class Client>
using SetupOf = atl::BrokerSetup<atl::BrokerTraits<Client>>;

/** @brief Whether a demo account reads market data with a real login beside it. */
template <class Client>
inline constexpr bool split_login = SetupOf<Client>::has_demo && SetupOf<Client>::demo_needs_real_market_data;

/** @brief The environment the broker trades in: its demo where it has one, else real money. */
template <class Client>
std::string trading_env() {
  return SetupOf<Client>::has_demo ? "demo" : "real";
}

/**
 * @brief The environment asked for: the one the broker trades in, its demo by default, or for a login the real one a
 *   demo reads market data with.
 * @throws std::invalid_argument for another, and for none where real money is traded.
 */
template <class Client>
std::string env_of(const std::string& broker, const std::optional<std::string>& env, bool login) {
  const auto trading = trading_env<Client>();
  if (env ? *env == trading || (login && split_login<Client> && *env == "real") : trading == "demo") {
    return env.value_or(trading);
  }
  if (!env) {
    throw std::invalid_argument(broker + " has no demo: write env=\"real\" to trade with real money");
  }
  const auto also = login && split_login<Client> ? " or 'real'" : "";
  throw std::invalid_argument("env '" + *env + "' is not available at " + broker + "; use '" + trading + "'" + also);
}

/** @brief The fields of a login of `env`: one that only reads market data names no account. */
template <class Client>
std::vector<atl::LoginField> fields_of(const std::string& env) {
  std::vector<atl::LoginField> fields;
  for (const auto& field : SetupOf<Client>::login_fields) {
    if (env == trading_env<Client>() || !field.trading_only_) {
      fields.push_back(field);
    }
  }
  return fields;
}

/** @brief A login as the library takes it. */
template <class Client>
struct Login {
  typename atl::BrokerTraits<Client>::Config config;
  std::string document;
  std::string origin; // for messages, such as "stored as kis/demo"
};

/** @brief The account a login names; none where the broker lists its accounts. */
template <class Client>
std::optional<typename atl::BrokerTraits<Client>::Account> account_of(const Login<Client>& login) {
  if constexpr (atl::BrokerCaps<Client>::has_account_discovery) {
    return std::nullopt;
  } else {
    typename atl::BrokerTraits<Client>::Account account;
    account.from_json_text(login.document, login.origin);
    return account;
  }
}

/** @brief The login in a document. @throws std::invalid_argument naming a field or `origin`, never a value. */
template <class Client>
Login<Client> read_login(std::string document, const std::string& env, std::string origin) {
  Login<Client> login{{}, std::move(document), std::move(origin)};
  try {
    login.config = atl::krx::login_config<typename atl::BrokerTraits<Client>::Config>(
      login.document, login.origin, env == trading_env<Client>()
    );
    if (atl::is_demo_login(login.config) != (env == "demo")) {
      throw std::invalid_argument("the login " + login.origin + " is not for env '" + env + "'");
    }
    if (env == trading_env<Client>()) {
      (void)account_of(login);
    }
  } catch (const std::exception& error) {
    throw std::invalid_argument(error.what());
  }
  return login;
}

/** @brief A login's document from one value per field, empty for none. @throws std::invalid_argument if one needed is. */
template <class Client>
std::string document_of(const std::string& env, const std::vector<std::string>& values) {
  boost::json::object document;
  if (SetupOf<Client>::has_demo) {
    document["demo"] = env == "demo";
  }
  const auto fields = fields_of<Client>(env);
  for (std::size_t i = 0; i < fields.size(); ++i) {
    if (!values.at(i).empty()) {
      document[fields[i].name_] = values[i];
    } else if (!fields[i].optional_) {
      throw std::invalid_argument(std::string(fields[i].name_) + " is empty");
    }
  }
  return boost::json::serialize(document);
}

/** @brief The document pyatl's `_login.stored` gives, or none. @throws What it says to raise, which holds no login. */
inline std::optional<std::string> stored_document(const std::string& name) {
  const auto answer = nb::module_::import_("pyatl._login").attr("stored")(name);
  if (const nb::object problem = answer[1]; !problem.is_none()) {
    PyErr_SetObject(reinterpret_cast<PyObject*>(Py_TYPE(problem.ptr())), problem.ptr());
    throw nb::python_error();
  }
  return nb::cast<std::optional<std::string>>(answer[0]);
}

/** @brief The login stored as `broker/env`, else, where one login is enough, the variables `<BROKER>_<FIELD>`. */
template <class Client>
Login<Client> find_login(const std::string& broker, const std::string& env) {
  const auto name = broker + "/" + env;
  if (auto document = stored_document(name)) {
    return read_login<Client>(std::move(*document), env, "stored as " + name);
  }
  std::vector<std::string> values;
  std::string variables;
  bool missing = split_login<Client>;
  for (const auto& field : fields_of<Client>(env)) {
    auto variable = broker + "_" + std::string(field.name_);
    for (auto& letter : variable) {
      letter = static_cast<char>(std::toupper(static_cast<unsigned char>(letter)));
    }
    const char* value = std::getenv(variable.c_str());
    values.emplace_back(value != nullptr ? value : "");
    if (!field.optional_) {
      missing = missing || values.back().empty();
      variables += (variables.empty() ? "" : " and ") + variable;
    }
  }
  if (missing) {
    throw std::invalid_argument(
      "no login is stored as " + name + ": call pyatl.login(\"" + broker + "\", env=\"" + env + "\")" +
      (split_login<Client> ? "" : ", or set " + variables)
    );
  }
  return read_login<Client>(document_of<Client>(env, values), env, "from " + variables);
}

/** @brief The stores cmdatl shares tokens and calendars through, so one key has one token on the computer. */
inline atl::network::ClientStores client_stores() {
  const auto tokens = atl::network::cache_folder("cmdatl/tokens");
  const auto calendars = atl::network::cache_folder("cmdatl/calendars");
  if (!tokens || !calendars) {
    throw std::runtime_error("set HOME or XDG_CACHE_HOME to an absolute path");
  }
  private_folder(*tokens);
  private_folder(*calendars);
  return atl::network::file_stores(*tokens, *calendars);
}

/** @brief A client at a run's pace (`network::run_paced_client`); sends nothing. */
template <class Client>
std::shared_ptr<Client> connect(
  boost::asio::ssl::context& tls, const Login<Client>& login, const atl::network::ClientStores& stores
) {
  try {
    return atl::network::run_paced_client<Client>(tls, login.config, stores);
  } catch (const std::exception& error) {
    throw std::invalid_argument(std::string(error.what()) + " (login " + login.origin + ")");
  }
}

/** @brief The journal's scope: the broker, the environment, and a digest of the login's first field and the account. */
template <class Client>
std::string scope_of(
  const std::string& broker, const std::string& env, const Login<Client>& login, const std::string& account
) {
  const auto document = boost::json::parse(login.document).as_object();
  const std::string first(document.at(SetupOf<Client>::login_fields[0].name_).as_string());
  const auto scope = atl::network::token_identity(
    broker, env, std::to_string(first.size()) + ":" + first + std::to_string(account.size()) + ":" + account
  );
  if (scope.empty()) {
    throw std::runtime_error("OpenSSL could not compute the journal's digest");
  }
  return scope;
}

/** @brief Real time, in waits short enough to see Ctrl-C; the first wait after it returns at once, as cmdatl's. */
inline auto broker_clock(Failure& failure) {
  auto signalled = [&failure] {
    failure.check_signals();
    return failure.interrupted() || failure.raised();
  };
  return atl::runner::SlicedClock(atl::runner::WakeOnce<decltype(signalled)>{signalled}, INTERRUPT_EVERY);
}

/** @brief Trades at `Client`'s broker until a stop. **This places orders.** Call it with the GIL held. */
template <class Client>
TradeResult trade_at(nb::handle strategy, const BrokerRun& asked) {
  using Setup = SetupOf<Client>;
  using Sessions = atl::live::BrokerSessions<Client>;
  static_assert(
    Setup::market && !Setup::login_fields.empty(), "pyatl trades where the traits state a market and login"
  );
  constexpr auto market = *Setup::market;
  const auto env = env_of<Client>(asked.broker, asked.env, false);

  atl::live::RunSettings run;
  run.interval_ = parse_interval(asked.interval);
  const bool daily_or_shorter = atl::bar_interval_length(run.interval_) || run.interval_ == atl::BarInterval::ONE_DAY;
  if (!daily_or_shorter || !atl::BrokerCaps<Client>::supports_interval(run.interval_)) {
    throw std::invalid_argument("interval '" + asked.interval + "' is not available at " + asked.broker);
  }
  for (const auto& symbol : asked.symbols) {
    run.universe_.push_back(atl::InstrumentId{market.country_, market.venue_, symbol});
  }
  run.country_ = market.country_;
  run.currency_ = atl::Currency(std::string(market.currency_));
  run.window_ = atl::live::session_window(market);
  run.default_route_ = Setup::requires_order_venue ? market.order_venue_ : atl::Venue::UNSPECIFIED;
  run.limits_ = limits_of(asked, atl::BrokerCaps<Client>::has_buying_power, run.currency_);
  // cmdatl's cadences and closing.
  run.schedule_.tick_ = std::chrono::seconds(10);
  run.schedule_.holdings_ = run.schedule_.working_orders_ = run.schedule_.buying_power_ = std::chrono::seconds(10);
  run.schedule_.bars_ = atl::bar_interval_length(run.interval_) ? std::chrono::seconds(10) : std::chrono::seconds(60);
  run.schedule_.data_ = std::chrono::seconds(60);
  run.closing_wait_ = std::chrono::seconds(30);
  run.final_rounds_ = 20;
  run.final_step_ = std::chrono::seconds(3);
  if (atl::live::ProvesTradingDay<typename Sessions::MarketSession>::value) {
    run.schedule_.calendar_ = std::chrono::minutes(1);
  }

  const auto login = find_login<Client>(asked.broker, env);
  std::optional<Login<Client>> reader;
  if (split_login<Client>) {
    reader = find_login<Client>(asked.broker, "real");
  }
  const RunLock lock(
    asked.lock_folder.empty() ? lock_folder() : std::filesystem::path(asked.lock_folder), asked.broker + "-" + env
  );
  const auto tls = atl::network::verified_tls();
  const auto stores = client_stores();
  Sessions sessions(connect(*tls, login, stores), reader ? connect(*tls, *reader, stores) : nullptr);
  atl::live::StartBudget budget;
  budget.token_minute_code_ = Setup::token_minute_code;
  auto market_budget = budget; // a session's own token minute
  const auto account = read_at_start(
    "the account",
    [&] {
      return atl::resolve_account(*sessions.client(), account_of(login));
    },
    budget
  );
  sessions.bind(account.selector_, run.universe_);
  PySys_FormatStderr(
    "pyatl: trading at %s (%s), login %s, journal %s\n", asked.broker.c_str(), env.c_str(), login.origin.c_str(),
    asked.journal.c_str()
  );
  return run_steps(
    strategy, sessions.trading(), sessions.market(), asked.journal,
    scope_of(asked.broker, env, login, account.display_number_), run, asked.warmup,
    RunFacts{Setup::unique_order_references, market.utc_offset_}, asked.amount("limit_offset"), broker_clock, budget,
    reader ? market_budget : budget
  );
}

template <class... Clients>
std::vector<std::string> names_of(atl::type_list<Clients...>) {
  return {std::string(atl::BrokerTraits<Clients>::name)...};
}

/** @brief The brokers pyatl trades at: the library's own. */
inline std::vector<std::string> broker_names() {
  return names_of(atl::builtin_brokers{});
}

/** @brief Calls `visit` with the named broker's `type_tag`. @throws std::invalid_argument for another name. */
template <class Visit>
auto at_broker(const std::string& broker, Visit visit) {
  auto result = atl::with_broker<atl::builtin_brokers>(broker, visit);
  if (!result) {
    std::string names;
    for (const auto& name : broker_names()) {
      names += ", '" + name + "'";
    }
    throw std::invalid_argument("broker '" + broker + "' is not supported; 'mock'" + names + " are");
  }
  return std::move(*result);
}

/** @brief The environment a login is for, and what to ask for it, in order. */
inline std::pair<std::string, std::vector<std::string>> login_prompts(
  const std::string& broker, const std::optional<std::string>& env
) {
  return at_broker(broker, [&](auto tag) {
    using Client = typename decltype(tag)::type;
    std::pair<std::string, std::vector<std::string>> out{env_of<Client>(broker, env, true), {}};
    for (const auto& field : fields_of<Client>(out.first)) {
      auto prompt = std::string(field.name_);
      std::replace(prompt.begin(), prompt.end(), '_', ' ');
      if (field.optional_) {
        prompt +=
          field.default_.empty() ? " (Enter to leave it out)" : " (Enter for " + std::string(field.default_) + ")";
      }
      out.second.push_back(std::move(prompt));
    }
    return out;
  });
}

/** @brief The document to store, checked by the library; nothing is sent. @param answers One per prompt. */
inline std::string login_document(
  const std::string& broker, const std::string& env, const std::vector<std::string>& answers
) {
  return at_broker(broker, [&](auto tag) {
    using Client = typename decltype(tag)::type;
    auto text = document_of<Client>(env_of<Client>(broker, env, true), answers);
    (void)read_login<Client>(text, env, "as typed");
    return text;
  });
}

/** @brief `trade_at` for the broker named. */
inline TradeResult trade_at_broker(nb::handle strategy, const BrokerRun& asked) {
  return at_broker(asked.broker, [&](auto tag) {
    return trade_at<typename decltype(tag)::type>(strategy, asked);
  });
}

} // namespace pyatl
