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
#include <cstddef>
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

/**
 * @brief The environment asked for: the broker's demo by default, or real money where it is written out.
 * @throws std::invalid_argument for one the broker does not have, and for none where it has no demo.
 */
template <class Client>
std::string env_of(const std::string& broker, const std::optional<std::string>& env) {
  constexpr bool has_demo = SetupOf<Client>::has_demo;
  if (!env && !has_demo) {
    throw std::invalid_argument(broker + " has no demo: write env=\"real\" to trade with real money");
  }
  auto asked = env.value_or("demo");
  if (asked != "real" && !(has_demo && asked == "demo")) {
    throw std::invalid_argument(
      "env '" + asked + "' is not available at " + broker + "; use " + (has_demo ? "'demo' or 'real'" : "'real'")
    );
  }
  return asked;
}

/** @brief The fields of a login of `env`; a real one that a demo may read market data with can name no account. */
template <class Client>
std::vector<atl::LoginField> fields_of(const std::string& env) {
  const auto& stated = SetupOf<Client>::login_fields;
  std::vector<atl::LoginField> fields(stated.begin(), stated.end());
  for (auto& field : fields) {
    field.optional_ = field.optional_ || (split_login<Client> && env == "real" && field.trading_only_);
  }
  return fields;
}

/** @brief Whether a login's document holds every field an account that trades needs. */
template <class Client>
bool names_account(const std::string& document) {
  const auto object = boost::json::parse(document).as_object();
  const auto& fields = SetupOf<Client>::login_fields;
  return std::all_of(fields.begin(), fields.end(), [&](const atl::LoginField& field) {
    return field.optional_ || object.contains(field.name_);
  });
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

/**
 * @brief The login in a document; one that `trades` must name its account.
 * @throws std::invalid_argument naming a field or `origin`, never a value.
 */
template <class Client>
Login<Client> read_login(std::string document, const std::string& env, std::string origin, bool trades) {
  Login<Client> login{{}, std::move(document), std::move(origin)};
  try {
    login.config =
      atl::krx::login_config<typename atl::BrokerTraits<Client>::Config>(login.document, login.origin, trades);
    if (atl::is_demo_login(login.config) != (env == "demo")) {
      throw std::invalid_argument("the login " + login.origin + " is not for env '" + env + "'");
    }
    if (trades) {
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

/** @brief The login stored as `broker/env`, else the environment variables' (`network::login_variables`). */
template <class Client>
Login<Client> find_login(const std::string& broker, const std::string& env, bool trades) {
  const auto name = broker + "/" + env;
  if (auto document = stored_document(name)) {
    return read_login<Client>(std::move(*document), env, "stored as " + name, trades);
  }
  const bool demo = env == "demo";
  std::string variables;
  for (const auto& [variable, field] : atl::network::login_variables<Client>(demo)) {
    if (!field.optional_ && (trades || !field.trading_only_)) {
      variables += (variables.empty() ? "" : " and ") + variable;
    }
  }
  if (auto document = atl::network::login_from_variables<Client>(demo)) {
    return read_login<Client>(std::move(*document), env, "from " + variables, trades);
  }
  throw std::invalid_argument(
    "no login is stored as " + name + ": call pyatl.login(\"" + broker + "\", env=\"" + env + "\"), or set " + variables
  );
}

/** @brief The stores cmdatl shares tokens and calendars through, so one key has one token on the computer. */
inline atl::network::ClientStores client_stores() {
  const auto tokens = atl::network::cache_folder("cmdatl/tokens");
  const auto calendars = atl::network::cache_folder("cmdatl/calendars");
  if (!tokens || !calendars) {
    throw std::runtime_error("set HOME or XDG_CACHE_HOME to an absolute path");
  }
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

/** @brief Trades at `Client`'s broker until a stop. **This places orders.** Call it with the GIL held. */
template <class Client>
TradeResult trade_at(nb::handle strategy, const BrokerRun& asked) {
  using Setup = SetupOf<Client>;
  using Sessions = atl::live::BrokerSessions<Client>;
  static_assert(
    Setup::market && !Setup::login_fields.empty(), "pyatl trades where the traits state a market and login"
  );
  constexpr auto market = *Setup::market;
  const auto env = env_of<Client>(asked.broker, asked.env);

  auto run = broker_settings<typename Sessions::MarketSession>(
    asked, asked.broker, market, atl::BrokerCaps<Client>::has_buying_power, atl::BrokerCaps<Client>::supports_interval
  );
  run.default_route_ = Setup::requires_order_venue ? market.order_venue_ : atl::Venue::UNSPECIFIED;

  const auto login = find_login<Client>(asked.broker, env, true);
  std::optional<Login<Client>> reader;
  if (split_login<Client> && env == "demo") {
    reader = find_login<Client>(asked.broker, "real", false);
  }
  const RunLock lock(lock_folder_of(asked), asked.broker + "-" + env);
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
    RunFacts{Setup::unique_order_references, market.utc_offset_}, asked.amount("limit_offset"),
    [](Failure& failure) {
      return broker_clock(failure);
    },
    budget, reader ? market_budget : budget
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
    std::pair<std::string, std::vector<std::string>> out{env_of<Client>(broker, env), {}};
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
    auto text = document_of<Client>(env_of<Client>(broker, env), answers);
    (void)read_login<Client>(text, env, "as typed", names_account<Client>(text));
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
