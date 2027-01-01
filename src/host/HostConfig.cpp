#include "bank/host/HostConfig.h"

#include "amp/link/AdpMultiaddr.h"
#include "common/ValueJson.h"
#include "core/base/EnvRead.h"
#include "crypto/SodiumUtil.h"
#include "core/product/status/StatusHttpProtocol.h"
#include "ledger/program/Series.h"
#include "ledger/program/Vault.h"

#include <algorithm>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <sstream>
#include <variant>
#include <vector>
#include <string_view>
#include <utility>

namespace pp::bank::host {

namespace {

using common::Object;
using common::Value;

/** Refuses a key of `object` not in `known`; `where` names the object in the error. */
Roe<void> onlyKnown(const Object& object, std::initializer_list<std::string_view> known, const std::string& where) {
  for (const auto& [key, value] : object.fields()) {
    bool found = false;
    for (const auto name : known) {
      found = found || key == name;
    }
    if (!found) {
      return Error("config: " + (where.empty() ? std::string("the file") : where) + " has no key `" + key + "`");
    }
  }
  return {};
}

/** A whole number at `key`, if there is one; `out` is kept when there is none. */
Roe<void> readU64(const Object& object, const std::string& key, const std::string& where, uint64_t& out) {
  const auto slot = object.fields().tryGet(key);
  if (!slot) {
    return {};
  }
  const auto value = common::asNonNegInt(slot->get());
  if (!value) {
    return Error("config: " + where + key + " is not a whole number of 0 or more");
  }
  out = *value;
  return {};
}

Roe<void> readString(const Object& object, const std::string& key, const std::string& where, std::string& out) {
  const auto slot = object.fields().tryGet(key);
  if (!slot) {
    return {};
  }
  const auto value = common::asString(slot->get());
  if (!value) {
    return Error("config: " + where + key + " is not text");
  }
  out = *value;
  return {};
}

Roe<void> readBool(const Object& object, const std::string& key, const std::string& where, bool& out) {
  const auto slot = object.fields().tryGet(key);
  if (!slot) {
    return {};
  }
  const auto* value = std::get_if<bool>(&slot->get());
  if (value == nullptr) {
    return Error("config: " + where + key + " is not true or false");
  }
  out = *value;
  return {};
}

Roe<void> readStrings(const Object& object, const std::string& key, const std::string& where,
                      std::vector<std::string>& out) {
  const auto slot = object.fields().tryGet(key);
  if (!slot) {
    return {};
  }
  const auto* array = common::asArray(slot->get());
  if (array == nullptr) {
    return Error("config: " + where + key + " is not a list");
  }
  std::vector<std::string> values;
  for (const auto& element : array->elements) {
    const auto text = common::asString(element);
    if (!text) {
      return Error("config: " + where + key + " holds something not text");
    }
    values.push_back(*text);
  }
  out = std::move(values);
  return {};
}

/** The object at `key`, or nullptr when there is none; an error when it is something else. */
Roe<const Object*> readObject(const Object& object, const std::string& key) {
  const auto slot = object.fields().tryGet(key);
  if (!slot) {
    return static_cast<const Object*>(nullptr);
  }
  const auto* inner = common::asObject(slot->get());
  if (inner == nullptr) {
    return Error("config: " + key + " is not an object");
  }
  return inner;
}

Roe<void> readPort(const Object& object, const std::string& where, int& out) {
  uint64_t port = static_cast<uint64_t>(out);
  if (auto read = readU64(object, "port", where, port); !read) {
    return read;
  }
  if (port > std::numeric_limits<uint16_t>::max()) {
    return Error("config: " + where + "port is past 65535");
  }
  out = static_cast<int>(port);
  return {};
}

Roe<void> readStatus(const Object& file, HostConfig& config) {
  auto status = readObject(file, "status");
  if (!status) {
    return status.error();
  }
  if (status.value() == nullptr) {
    return {};
  }
  const Object& s = *status.value();
  if (auto known = onlyKnown(s, {"bind", "token"}, "status"); !known) {
    return known;
  }
  std::string bind;
  if (auto read = readString(s, "bind", "status.", bind); !read) {
    return read;
  }
  StatusOptions options = config.status.value_or(StatusOptions{});
  if (auto read = readString(s, "token", "status.", options.token); !read) {
    return read;
  }
  if (s.contains("bind")) {
    if (bind == "off") {
      config.status.reset();
      return {};
    }
    const auto parsed = core::ParseStatusHttpBind(bind);
    if (!parsed) {
      return Error("config: status.bind is not `host:port`, a port or `off`: " + bind);
    }
    options.host = parsed->host;
    options.port = parsed->port;
  }
  config.status = options;
  return {};
}

Roe<void> readMesh(const Object& file, MeshOptions& mesh) {
  auto found = readObject(file, "mesh");
  if (!found) {
    return found.error();
  }
  if (found.value() == nullptr) {
    return {};
  }
  const Object& m = *found.value();
  if (auto known = onlyKnown(
          m, {"udp_port", "bootstrap_peers", "advertise_multiaddrs", "router_mapping", "reachability_probe"}, "mesh");
      !known) {
    return known;
  }
  uint64_t port = mesh.udpPort;
  if (auto read = readU64(m, "udp_port", "mesh.", port); !read) {
    return read;
  }
  if (port > std::numeric_limits<uint16_t>::max()) {
    return Error("config: mesh.udp_port is past 65535");
  }
  mesh.udpPort = static_cast<uint16_t>(port);
  if (auto read = readStrings(m, "bootstrap_peers", "mesh.", mesh.bootstrapPeers); !read) {
    return read;
  }
  if (auto read = readStrings(m, "advertise_multiaddrs", "mesh.", mesh.advertiseMultiaddrs); !read) {
    return read;
  }
  if (auto read = readBool(m, "router_mapping", "mesh.", mesh.routerMapping); !read) {
    return read;
  }
  return readBool(m, "reachability_probe", "mesh.", mesh.reachabilityProbe);
}

Roe<void> readBook(const Object& file, BookSettings& book) {
  auto found = readObject(file, "book");
  if (!found) {
    return found.error();
  }
  if (found.value() == nullptr) {
    return {};
  }
  const Object& b = *found.value();
  if (auto known = onlyKnown(
          b,
          {"series", "vault", "bond", "cap", "least_deposit", "open_refs", "hold_max_days", "fees", "start_slot",
           "period_slots", "deadline_slots", "grace_slots", "kept", "genesis_ms", "slot_ms", "provider"},
          "book");
      !known) {
    return known;
  }
  uint64_t genesisMs = static_cast<uint64_t>(book.clock.genesisMs);
  for (auto [key, out] :
       std::initializer_list<std::pair<const char*, uint64_t*>>{{"series", &book.series},
                                                                {"vault", &book.vault},
                                                                {"bond", &book.bond},
                                                                {"cap", &book.cap},
                                                                {"least_deposit", &book.leastDeposit},
                                                                {"open_refs", &book.openRefs},
                                                                {"hold_max_days", &book.holdMaxDays},
                                                                {"start_slot", &book.startSlot},
                                                                {"period_slots", &book.periodSlots},
                                                                {"deadline_slots", &book.deadlineSlots},
                                                                {"grace_slots", &book.graceSlots},
                                                                {"kept", &book.kept},
                                                                {"genesis_ms", &genesisMs},
                                                                {"slot_ms", &book.clock.slotMs}}) {
    if (auto read = readU64(b, key, "book.", *out); !read) {
      return read;
    }
  }
  if (genesisMs > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
    return Error("config: book.genesis_ms is too big");
  }
  book.clock.genesisMs = static_cast<int64_t>(genesisMs);
  if (auto read = readString(b, "provider", "book.", book.provider); !read) {
    return read;
  }
  auto fees = readObject(b, "fees");
  if (!fees) {
    return fees.error();
  }
  if (fees.value() != nullptr) {
    for (const auto& [name, value] : fees.value()->fields()) {
      const auto call = contract::callNamed(name);
      if (!call) {
        return Error("config: book.fees has no call `" + name + "`");
      }
      const auto fee = common::asNonNegInt(value);
      if (!fee) {
        return Error("config: book.fees." + name + " is not a whole number of 0 or more");
      }
      book.fees[*call] = *fee;
    }
  }
  return {};
}

Roe<void> readLedger(const Object& file, std::optional<LedgerSettings>& ledger) {
  auto found = readObject(file, "ledger");
  if (!found) {
    return found.error();
  }
  if (found.value() == nullptr) {
    return {};
  }
  const Object& l = *found.value();
  if (auto known = onlyKnown(l, {"relay", "genesis_hash", "step_ms", "account", "rent_weeks"}, "ledger"); !known) {
    return known;
  }
  LedgerSettings settings;
  if (auto read = readString(l, "relay", "ledger.", settings.relay); !read) {
    return read;
  }
  if (auto read = readString(l, "genesis_hash", "ledger.", settings.genesisHash); !read) {
    return read;
  }
  uint64_t stepMs = static_cast<uint64_t>(settings.step.count());
  if (auto read = readU64(l, "step_ms", "ledger.", stepMs); !read) {
    return read;
  }
  settings.step = std::chrono::milliseconds(static_cast<int64_t>(std::min<uint64_t>(stepMs, 86'400'000)));
  if (auto read = readU64(l, "account", "ledger.", settings.account); !read) {
    return read;
  }
  if (auto read = readU64(l, "rent_weeks", "ledger.", settings.rentWeeks); !read) {
    return read;
  }
  ledger = std::move(settings);
  return {};
}

/** A whole number at `key` that fits 32 bits, if there is one. */
Roe<void> readU32(const Object& object, const std::string& key, const std::string& where, uint32_t& out) {
  uint64_t wide = out;
  if (auto read = readU64(object, key, where, wide); !read) {
    return read;
  }
  if (wide > std::numeric_limits<uint32_t>::max()) {
    return Error("config: " + where + key + " is too big");
  }
  out = static_cast<uint32_t>(wide);
  return {};
}

Roe<void> readSetup(const Object& file, SetupSettings& setup) {
  auto found = readObject(file, "setup");
  if (!found) {
    return found.error();
  }
  if (found.value() == nullptr) {
    return {};
  }
  const Object& s = *found.value();
  if (auto known = onlyKnown(s,
                             {"stake", "check_window_slots", "release_delay_slots", "prover_share", "rent_periods",
                              "late_fee", "deposits_kept", "payouts_kept"},
                             "setup");
      !known) {
    return known;
  }
  for (auto [key, out] :
       std::initializer_list<std::pair<const char*, uint64_t*>>{{"stake", &setup.stake},
                                                                {"check_window_slots", &setup.checkWindowSlots},
                                                                {"release_delay_slots", &setup.releaseDelaySlots}}) {
    if (auto read = readU64(s, key, "setup.", *out); !read) {
      return read;
    }
  }
  for (auto [key, out] :
       std::initializer_list<std::pair<const char*, uint32_t*>>{{"rent_periods", &setup.rentPeriods},
                                                                {"late_fee", &setup.lateFee},
                                                                {"deposits_kept", &setup.depositsKept},
                                                                {"payouts_kept", &setup.payoutsKept}}) {
    if (auto read = readU32(s, key, "setup.", *out); !read) {
      return read;
    }
  }
  if (s.fields().tryGet("prover_share")) {
    uint32_t share = 0;
    if (auto read = readU32(s, "prover_share", "setup.", share); !read) {
      return read;
    }
    setup.proverShare = share;
  }
  return {};
}

} // namespace

Roe<std::string> genesisHashBytes(const std::string& hex) {
  auto bytes = crypto::HexToBytes(hex);
  if (hex.size() != 64 || !bytes || bytes->size() != 32) {
    return Error("config: ledger.genesis_hash is not 64 hex digits: " + hex);
  }
  return std::string(bytes->begin(), bytes->end());
}

Roe<HostConfig> parseHostConfig(const std::string& json) {
  auto parsed = common::ParseObject(json);
  if (!parsed) {
    return Error("config: not a JSON object: " + parsed.error().message);
  }
  const Object& file = parsed.value();
  if (auto known = onlyKnown(
          file,
          {"config_version", "data_dir", "network", "http", "status", "mesh", "tick_ms", "book", "ledger", "setup"},
          "");
      !known) {
    return known.error();
  }
  HostConfig config;
  uint64_t version = 1;
  if (auto read = readU64(file, "config_version", "", version); !read) {
    return read.error();
  }
  if (version != 1) {
    return Error("config: config_version " + std::to_string(version) + " is newer than this build's (1)");
  }
  if (auto read = readString(file, "data_dir", "", config.dataDir); !read) {
    return read.error();
  }
  if (auto read = readString(file, "network", "", config.network); !read) {
    return read.error();
  }
  uint64_t tickMs = static_cast<uint64_t>(config.tick.count());
  if (auto read = readU64(file, "tick_ms", "", tickMs); !read) {
    return read.error();
  }
  config.tick = std::chrono::milliseconds(static_cast<int64_t>(std::min<uint64_t>(tickMs, 86'400'000)));

  auto http = readObject(file, "http");
  if (!http) {
    return http.error();
  }
  if (http.value() != nullptr) {
    const Object& h = *http.value();
    if (auto known = onlyKnown(h, {"host", "port", "base", "tls_cert", "tls_key"}, "http"); !known) {
      return known.error();
    }
    if (auto read = readString(h, "host", "http.", config.http.host); !read) {
      return read.error();
    }
    if (auto read = readPort(h, "http.", config.http.port); !read) {
      return read.error();
    }
    if (auto read = readString(h, "base", "http.", config.http.base); !read) {
      return read.error();
    }
    if (auto read = readString(h, "tls_cert", "http.", config.http.tlsCertFile); !read) {
      return read.error();
    }
    if (auto read = readString(h, "tls_key", "http.", config.http.tlsKeyFile); !read) {
      return read.error();
    }
  }
  if (auto read = readStatus(file, config); !read) {
    return read.error();
  }
  if (auto read = readMesh(file, config.mesh); !read) {
    return read.error();
  }
  if (auto read = readBook(file, config.book); !read) {
    return read.error();
  }
  if (auto read = readSetup(file, config.setup); !read) {
    return read.error();
  }
  if (auto read = readLedger(file, config.ledger); !read) {
    return read.error();
  }
  return config;
}

Roe<void> applyHostEnvironment(HostConfig& config) {
  if (const char* value = core::EnvOrNull("PP_BANK_DATA_DIR")) {
    config.dataDir = value;
  }
  if (const char* value = core::EnvOrNull("PP_BANK_NETWORK")) {
    config.network = value;
  }
  if (const char* value = core::EnvOrNull("PP_BANK_HTTP_HOST")) {
    config.http.host = value;
  }
  if (const char* value = core::EnvOrNull("PP_BANK_HTTP_TLS_CERT")) {
    config.http.tlsCertFile = value;
  }
  if (const char* value = core::EnvOrNull("PP_BANK_HTTP_TLS_KEY")) {
    config.http.tlsKeyFile = value;
  }
  if (const char* value = core::EnvOrNull("PP_BANK_HTTP_PORT")) {
    const auto port = core::ParseLimit(value, core::LimitRange::NonNegative, std::numeric_limits<uint16_t>::max());
    if (!port) {
      return Error(std::string("PP_BANK_HTTP_PORT is not a port: ") + value);
    }
    config.http.port = static_cast<int>(*port);
  }
  if (const char* value = core::EnvOrNull("PP_BANK_MESH_UDP_PORT")) {
    const auto port = core::ParseLimit(value, core::LimitRange::NonNegative, std::numeric_limits<uint16_t>::max());
    if (!port) {
      return Error(std::string("PP_BANK_MESH_UDP_PORT is not a port: ") + value);
    }
    config.mesh.udpPort = static_cast<uint16_t>(*port);
  }
  if (const char* value = core::EnvOrNull("PP_BANK_STATUS")) {
    if (std::string_view(value) == "off") {
      config.status.reset();
    } else {
      const auto bind = core::ParseStatusHttpBind(value);
      if (!bind) {
        return Error(std::string("PP_BANK_STATUS is not `host:port`, a port or `off`: ") + value);
      }
      StatusOptions options = config.status.value_or(StatusOptions{});
      options.host = bind->host;
      options.port = bind->port;
      config.status = options;
    }
  }
  if (const char* value = core::EnvOrNull("PP_BANK_STATUS_TOKEN"); value != nullptr && config.status) {
    config.status->token = value;
  }
  if (const char* value = core::EnvOrNull("PP_BANK_LEDGER_RELAY")) {
    config.ledger = config.ledger.value_or(LedgerSettings{});
    config.ledger->relay = value;
  }
  if (const char* value = core::EnvOrNull("PP_BANK_LEDGER_GENESIS_HASH")) {
    config.ledger = config.ledger.value_or(LedgerSettings{});
    config.ledger->genesisHash = value;
  }
  return {};
}

Roe<void> checkHostConfig(const HostConfig& config) {
  if (config.dataDir.empty()) {
    return Error("config: no data_dir (or PP_BANK_DATA_DIR)");
  }
  const auto& book = config.book;
  if (book.series == 0 || book.vault == 0) {
    return Error("config: book.series and book.vault are the ledger's account numbers, not 0");
  }
  if (book.series == book.vault || (book.bond != 0 && (book.bond == book.series || book.bond == book.vault))) {
    return Error("config: book.series, book.vault and book.bond are three accounts");
  }
  if (book.periodSlots == 0 || book.clock.slotMs == 0) {
    return Error("config: book.period_slots and book.slot_ms are above 0");
  }
  // The series program's own bound on a span (projects/host DESIGN § 2, "Settings bounded at every start"); with a slot
  // at most an hour, a span in milliseconds stays far inside 63 bits.
  constexpr uint64_t MOST_SLOTS = uint64_t{1} << 40;
  for (const auto& [name, slots] :
       {std::pair{"book.start_slot", book.startSlot}, std::pair{"book.period_slots", book.periodSlots},
        std::pair{"book.deadline_slots", book.deadlineSlots}, std::pair{"book.grace_slots", book.graceSlots}}) {
    if (slots > MOST_SLOTS) {
      return Error(std::string("config: ") + name + " is at most 2^40");
    }
  }
  if (book.clock.slotMs > 3'600'000) {
    return Error("config: book.slot_ms is at most 3600000 (an hour)");
  }
  if (book.openRefs == 0) {
    return Error("config: book.open_refs is above 0");
  }
  if (book.holdMaxDays == 0 || book.holdMaxDays > 365) {
    return Error("config: book.hold_max_days is 1 to 365");
  }
  if (book.kept == 0 || book.kept > ledger::program::series::Params::MAX_KEPT) {
    return Error("config: book.kept is 1 to " + std::to_string(ledger::program::series::Params::MAX_KEPT));
  }
  if (!config.http.base.empty() && (config.http.base.front() != '/' || config.http.base.back() == '/')) {
    return Error("config: http.base starts with `/` and doesn't end with one");
  }
  if (config.network.empty()) {
    return Error("config: network is empty (describe names it, and every account signs for it)");
  }
  if (config.status && !core::IsLoopbackStatusBindHost(config.status->host) && config.status->token.empty()) {
    return Error("config: a status page off loopback (" + config.status->host + ") needs a token");
  }
  if (config.http.tlsCertFile.empty() != config.http.tlsKeyFile.empty()) {
    return Error("config: http.tls_cert and http.tls_key go together");
  }
  if (config.tick.count() <= 0) {
    return Error("config: tick_ms is above 0");
  }
  if (config.ledger) {
    // The relay is reached by its PeerId, which Amp authenticates: an address alone could be anyone's.
    const auto relay = amp::ParseAdpMultiaddr(config.ledger->relay);
    if (!relay || relay->peer_id.empty()) {
      return Error("config: ledger.relay is not the relay's Amp multiaddr with its PeerId (" +
                   (relay ? std::string("no PeerId") : relay.error().message) + "): " + config.ledger->relay);
    }
    if (auto hash = genesisHashBytes(config.ledger->genesisHash); !hash) {
      return hash.error();
    }
    if (config.ledger->step.count() <= 0) {
      return Error("config: ledger.step_ms is above 0");
    }
    if (config.ledger->rentWeeks > 520) {
      return Error("config: ledger.rent_weeks is at most 520");
    }
  }
  return {};
}

Roe<void> checkSetupConfig(const HostConfig& config) {
  if (!config.ledger) {
    return Error("config: the setup needs a ledger (ledger.relay and ledger.genesis_hash)");
  }
  if (config.ledger->account == 0) {
    return Error("config: the setup needs ledger.account, the bank's ledger account");
  }
  if (config.book.bond == 0) {
    return Error("config: the setup needs book.bond, the id it makes the bond at");
  }
  const SetupSettings& s = config.setup;
  if (s.stake == 0) {
    return Error("config: setup.stake is above 0");
  }
  constexpr uint32_t MOST_KEPT = ledger::program::vault::Terms::MAX_KEPT;
  if (s.depositsKept == 0 || s.depositsKept > MOST_KEPT || s.payoutsKept == 0 || s.payoutsKept > MOST_KEPT) {
    return Error("config: setup.deposits_kept and setup.payouts_kept are 1 to " + std::to_string(MOST_KEPT));
  }
  return {};
}

Roe<HostConfig> loadHostConfig(const std::string& path) {
  HostConfig config;
  if (!path.empty()) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
      return Error("config: can't read " + path);
    }
    std::ostringstream text;
    text << in.rdbuf();
    auto parsed = parseHostConfig(text.str());
    if (!parsed) {
      return Error(parsed.error().message + " (" + path + ")");
    }
    config = std::move(parsed.value());
  }
  if (auto env = applyHostEnvironment(config); !env) {
    return env.error();
  }
  if (auto checked = checkHostConfig(config); !checked) {
    return checked.error();
  }
  return config;
}

std::string hostConfigPath(int argc, const char* const* argv) {
  for (int i = 1; i + 1 < argc; ++i) {
    if (std::string_view(argv[i]) == "--config") {
      return argv[i + 1];
    }
  }
  if (const char* value = core::EnvOrNull("PP_BANK_CONFIG")) {
    return value;
  }
  return {};
}

} // namespace pp::bank::host
