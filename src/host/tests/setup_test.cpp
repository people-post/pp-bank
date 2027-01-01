// The binary's settings and data folder (projects/host DESIGN § 3).

#include "bank/host/DataFolder.h"
#include "bank/host/HostConfig.h"
#include "bank/host/Teller.h"

#include "amp/L1/Types.h"
#include "common/ValueJson.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <utility>
#include <iterator>
#include <string>
#include <vector>

using namespace pp;
using namespace pp::bank::host;
using pp::bank::contract::CallName;

namespace {

const std::string RELAY = "/ip4/192.0.2.7/udp/4433/adp/" + std::to_string(pp::adp::kWireVersion) + "/p2p/12D3KooWRelay";

const char* const FILE_TEXT = R"({
  "config_version": 1,
  "data_dir": "/var/lib/pp-bank",
  "network": "testnet",
  "http": { "host": "0.0.0.0", "port": 8443, "base": "/bank" },
  "status": { "bind": "127.0.0.1:18531", "token": "t" },
  "mesh": { "udp_port": 4433, "bootstrap_peers": ["/ip4/192.0.2.1/udp/443/adp"], "router_mapping": true },
  "tick_ms": 500,
  "book": {
    "series": 7, "vault": 9, "cap": "5000", "least_deposit": 10,
    "fees": { "transfer": 2, "withdraw": 3 },
    "start_slot": 0, "period_slots": 100, "deadline_slots": 20, "grace_slots": 10,
    "genesis_ms": 0, "slot_ms": 1000, "provider": ""
  }
})";

/** Sets an environment variable for the test's life. */
class ScopedEnv {
public:
  ScopedEnv(const char* name, const char* value) : name_(name) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
  }
  ~ScopedEnv() {
#ifdef _WIN32
    _putenv_s(name_, "");
#else
    unsetenv(name_);
#endif
  }
  ScopedEnv(const ScopedEnv&) = delete;
  ScopedEnv& operator=(const ScopedEnv&) = delete;

private:
  const char* name_;
};

std::filesystem::path testDir() {
  return std::filesystem::temp_directory_path() /
         (std::string("pp_bank_setup_") + ::testing::UnitTest::GetInstance()->current_test_info()->name());
}

HostConfig config(const std::filesystem::path& dir) {
  auto parsed = parseHostConfig(FILE_TEXT);
  EXPECT_TRUE(parsed) << parsed.error().message;
  HostConfig c = parsed ? parsed.value() : HostConfig{};
  c.dataDir = dir.string();
  return c;
}

} // namespace

TEST(HostConfigTest, TheFileIsRead) {
  auto parsed = parseHostConfig(FILE_TEXT);
  ASSERT_TRUE(parsed) << parsed.error().message;
  const auto& c = parsed.value();
  EXPECT_EQ(c.dataDir, "/var/lib/pp-bank");
  EXPECT_EQ(c.http.host, "0.0.0.0");
  EXPECT_EQ(c.http.port, 8443);
  EXPECT_EQ(c.http.base, "/bank");
  ASSERT_TRUE(c.status);
  EXPECT_EQ(c.status->port, 18531);
  EXPECT_EQ(c.status->token, "t");
  EXPECT_EQ(c.mesh.udpPort, 4433);
  ASSERT_EQ(c.mesh.bootstrapPeers.size(), 1u);
  EXPECT_TRUE(c.mesh.routerMapping);
  EXPECT_TRUE(c.mesh.reachabilityProbe) << "the default";
  EXPECT_EQ(c.tick.count(), 500);
  EXPECT_EQ(c.book.series, 7u);
  EXPECT_EQ(c.book.cap, 5000u) << "an amount as decimal text, as describe states it";
  EXPECT_EQ(c.book.fees.at(CallName::Transfer), 2u);
  EXPECT_EQ(c.book.fees.at(CallName::Withdraw), 3u);
  EXPECT_EQ(c.book.clock.slotMs, 1000u);
  EXPECT_EQ(c.book.holdMaxDays, 30u) << "the default";
  EXPECT_TRUE(checkHostConfig(c));
}

TEST(HostConfigTest, AnUnknownKeyIsRefused) {
  EXPECT_FALSE(parseHostConfig(R"({"data_dri": "/x"})"));
  EXPECT_FALSE(parseHostConfig(R"({"book": {"seris": 7}})"));
  EXPECT_FALSE(parseHostConfig(R"({"book": {"fees": {"settle_up": 1}}})"));
  EXPECT_FALSE(parseHostConfig(R"({"http": {"port": 70000}})"));
  EXPECT_FALSE(parseHostConfig(R"({"mesh": {"router_mapping": "yes"}})"));
  EXPECT_FALSE(parseHostConfig(R"({"mesh": {"bootstrap_peers": [1]}})"));
  EXPECT_FALSE(parseHostConfig(R"({"config_version": 2})")) << "a newer file than the build";
  EXPECT_FALSE(parseHostConfig("[]"));
}

TEST(HostConfigTest, TheStatusPageCanBeOff) {
  auto parsed = parseHostConfig(R"({"status": {"bind": "off"}})");
  ASSERT_TRUE(parsed) << parsed.error().message;
  EXPECT_FALSE(parsed.value().status);
}

TEST(HostConfigTest, TheEnvironmentGoesOverTheFile) {
  auto parsed = parseHostConfig(FILE_TEXT);
  ASSERT_TRUE(parsed);
  auto c = parsed.value();
  {
    ScopedEnv dir("PP_BANK_DATA_DIR", "/srv/bank");
    ScopedEnv port("PP_BANK_HTTP_PORT", "9443");
    ScopedEnv status("PP_BANK_STATUS", "18600");
    ScopedEnv token("PP_BANK_STATUS_TOKEN", "from-env");
    ASSERT_TRUE(applyHostEnvironment(c));
  }
  EXPECT_EQ(c.dataDir, "/srv/bank");
  EXPECT_EQ(c.http.port, 9443);
  ASSERT_TRUE(c.status);
  EXPECT_EQ(c.status->host, "127.0.0.1") << "a bare port is loopback";
  EXPECT_EQ(c.status->port, 18600);
  EXPECT_EQ(c.status->token, "from-env");

  ScopedEnv bad("PP_BANK_HTTP_PORT", "http");
  EXPECT_FALSE(applyHostEnvironment(c));
}

TEST(HostConfigTest, ABankNeedsItsSeriesAndPeriods) {
  HostConfig c;
  EXPECT_FALSE(checkHostConfig(c)) << "no data folder";
  c.dataDir = "/x";
  EXPECT_FALSE(checkHostConfig(c)) << "no series";
  c.book.series = 7;
  c.book.vault = 9;
  EXPECT_FALSE(checkHostConfig(c)) << "no periods";
  c.book.periodSlots = 100;
  c.book.clock.slotMs = 1000;
  EXPECT_TRUE(checkHostConfig(c));
  c.http.base = "/bank/";
  EXPECT_FALSE(checkHostConfig(c));
  c.http.base = "/bank";
  c.http.tlsCertFile = "/etc/pp-bank/cert.pem";
  EXPECT_FALSE(checkHostConfig(c)) << "a certificate without its key";
  c.http.tlsKeyFile = "/etc/pp-bank/key.pem";
  EXPECT_TRUE(checkHostConfig(c));
  c.network = "";
  EXPECT_FALSE(checkHostConfig(c)) << "describe names the network";
  c.network = "testnet";
  c.status = StatusOptions{"0.0.0.0", 18531, ""};
  EXPECT_FALSE(checkHostConfig(c)) << "a status page off loopback needs a token";
  c.status->token = "t";
  EXPECT_TRUE(checkHostConfig(c));
}

TEST(HostConfigTest, ALedgerIsItsRelayByPeerIdAndItsGenesis) {
  const std::string hash(64, 'a');
  auto parsed = parseHostConfig(R"({"ledger": {"relay": ")" + RELAY + R"(", "genesis_hash": ")" + hash +
                                R"(", "step_ms": 500}})");
  ASSERT_TRUE(parsed) << parsed.error().message;
  ASSERT_TRUE(parsed.value().ledger);
  EXPECT_EQ(parsed.value().ledger->step, std::chrono::milliseconds(500));
  EXPECT_EQ(genesisHashBytes(hash).value(), std::string(32, '\xaa'));
  EXPECT_FALSE(parseHostConfig(R"({"ledger": {"relays": []}})"));
  EXPECT_FALSE(parseHostConfig(R"({})").value().ledger) << "unbound unless named";

  HostConfig c = config("/x");
  c.ledger = parsed.value().ledger;
  EXPECT_TRUE(checkHostConfig(c));
  c.ledger->relay = "/ip4/192.0.2.7/udp/4433/adp/" + std::to_string(pp::adp::kWireVersion);
  EXPECT_FALSE(checkHostConfig(c)) << "an address alone could be anyone's";
  c.ledger->relay = "/ip4/192.0.2.7/udp/4433/adp/p2p/12D3KooWRelay";
  EXPECT_FALSE(checkHostConfig(c)) << "no wire version";
  c.ledger->relay = RELAY;
  c.ledger->genesisHash = hash.substr(2);
  EXPECT_FALSE(checkHostConfig(c)) << "31 bytes";
  c.ledger->genesisHash = std::string(64, 'g');
  EXPECT_FALSE(checkHostConfig(c));
}

TEST(HostConfigTest, TheSetupsRowsAreReadAndChecked) {
  const std::string hash(64, 'a');
  auto parsed = parseHostConfig(R"({"book": {"series": 7, "vault": 9, "bond": 11, "period_slots": 100, "slot_ms": 1000},
    "ledger": {"relay": ")" + RELAY +
                                R"(", "genesis_hash": ")" + hash + R"(", "account": 1234, "rent_weeks": 6},
    "setup": {"stake": 5000, "check_window_slots": 90000, "release_delay_slots": 700000, "prover_share": 500,
              "rent_periods": 2, "late_fee": 150, "deposits_kept": 64, "payouts_kept": 32}})");
  ASSERT_TRUE(parsed) << parsed.error().message;
  HostConfig c = parsed.value();
  c.dataDir = "/x";
  EXPECT_EQ(c.book.bond, 11u);
  EXPECT_EQ(c.ledger->account, 1234u);
  EXPECT_EQ(c.ledger->rentWeeks, 6u);
  EXPECT_EQ(c.setup.stake, 5000u);
  EXPECT_EQ(c.setup.checkWindowSlots, 90000u);
  EXPECT_EQ(c.setup.releaseDelaySlots, 700000u);
  EXPECT_EQ(c.setup.proverShare, 500u);
  EXPECT_EQ(c.setup.rentPeriods, 2u);
  EXPECT_EQ(c.setup.lateFee, 150u);
  EXPECT_EQ(c.setup.depositsKept, 64u);
  EXPECT_EQ(c.setup.payoutsKept, 32u);
  EXPECT_TRUE(checkHostConfig(c));
  EXPECT_TRUE(checkSetupConfig(c));
  EXPECT_FALSE(parseHostConfig(R"({"setup": {"stakes": 1}})"));
  EXPECT_FALSE(parseHostConfig(R"({"setup": {"late_fee": 4294967296}})")) << "past 32 bits";
  EXPECT_FALSE(parseHostConfig("{}").value().setup.proverShare) << "absent: the network's most";

  HostConfig wrong = c;
  wrong.book.bond = wrong.book.vault;
  EXPECT_FALSE(checkHostConfig(wrong)) << "three accounts";
  for (const auto& change : std::vector<std::function<void(HostConfig&)>>{
           [](HostConfig& h) { h.ledger.reset(); }, [](HostConfig& h) { h.ledger->account = 0; },
           [](HostConfig& h) { h.book.bond = 0; }, [](HostConfig& h) { h.setup.stake = 0; },
           [](HostConfig& h) { h.setup.depositsKept = 0; },
           [](HostConfig& h) { h.setup.payoutsKept = (1u << 20) + 1; }}) {
    HostConfig h = c;
    change(h);
    EXPECT_FALSE(checkSetupConfig(h));
  }
}

// From review: the bounds the setup checked hold at every start, the bank's too, the setting named.
TEST(HostConfigTest, TheBoundsAreCheckedAtEveryStart) {
  const std::string hash(64, 'a');
  auto parsed =
      parseHostConfig(R"({"book": {"series": 7, "vault": 9, "period_slots": 100, "slot_ms": 1000, "hold_max_days": 365},
    "ledger": {"relay": ")" +
                      RELAY + R"(", "genesis_hash": ")" + hash + R"("}})");
  ASSERT_TRUE(parsed) << parsed.error().message;
  HostConfig c = parsed.value();
  c.dataDir = "/x";
  constexpr uint64_t MOST = uint64_t{1} << 40;
  c.book.startSlot = c.book.periodSlots = c.book.deadlineSlots = c.book.graceSlots = MOST;
  c.book.clock.slotMs = 3'600'000;
  c.ledger->rentWeeks = 520;
  ASSERT_EQ(c.book.holdMaxDays, 365u);
  ASSERT_TRUE(checkHostConfig(c)) << "at the bounds";
  for (const auto& [setting, change] : std::vector<std::pair<std::string, std::function<void(HostConfig&)>>>{
           {"book.start_slot", [&](HostConfig& h) { h.book.startSlot = MOST + 1; }},
           {"book.period_slots", [&](HostConfig& h) { h.book.periodSlots = MOST + 1; }},
           {"book.deadline_slots", [&](HostConfig& h) { h.book.deadlineSlots = MOST + 1; }},
           {"book.grace_slots", [&](HostConfig& h) { h.book.graceSlots = MOST + 1; }},
           {"book.slot_ms", [](HostConfig& h) { h.book.clock.slotMs = 3'600'001; }},
           {"book.hold_max_days", [](HostConfig& h) { h.book.holdMaxDays = 366; }},
           {"book.hold_max_days", [](HostConfig& h) { h.book.holdMaxDays = 0; }},
           {"ledger.rent_weeks", [](HostConfig& h) { h.ledger->rentWeeks = 521; }}}) {
    HostConfig h = c;
    change(h);
    const auto checked = checkHostConfig(h);
    ASSERT_FALSE(checked) << setting;
    EXPECT_NE(checked.error().message.find(setting), std::string::npos) << checked.error().message;
  }
}

TEST(HostConfigTest, TheEnvironmentCanBindALedger) {
  HostConfig c = config("/x");
  ScopedEnv relay("PP_BANK_LEDGER_RELAY", RELAY.c_str());
  ScopedEnv hash("PP_BANK_LEDGER_GENESIS_HASH", std::string(64, 'b').c_str());
  ASSERT_TRUE(applyHostEnvironment(c));
  ASSERT_TRUE(c.ledger);
  EXPECT_EQ(c.ledger->relay, RELAY);
  EXPECT_TRUE(checkHostConfig(c));
}

TEST(HostConfigTest, TheConfigFileIsNamedByFlagOrEnvironment) {
  const char* argv[] = {"pp-bank", "--config", "/etc/pp-bank.json"};
  EXPECT_EQ(hostConfigPath(3, argv), "/etc/pp-bank.json");
  ScopedEnv env("PP_BANK_CONFIG", "/env/pp-bank.json");
  EXPECT_EQ(hostConfigPath(1, argv), "/env/pp-bank.json");
}

TEST(DataFolderTest, TheSeedsAreMadeOnceAndKept) {
  const auto dir = testDir();
  std::filesystem::remove_all(dir);
  std::string transport;
  {
    auto folder = DataFolder::open(dir.string());
    ASSERT_TRUE(folder) << folder.error().message;
    const auto& seeds = folder.value()->seeds();
    EXPECT_EQ(seeds.transport.size(), 32u);
    EXPECT_NE(seeds.transport, seeds.receipt);
    EXPECT_NE(seeds.receipt, seeds.account);
    transport = seeds.transport;
    EXPECT_FALSE(DataFolder::open(dir.string())) << "a second process on the folder is refused";
  }
  auto again = DataFolder::open(dir.string());
  ASSERT_TRUE(again) << again.error().message;
  EXPECT_EQ(again.value()->seeds().transport, transport);
  again.value().reset();
  std::filesystem::remove_all(dir);
}

TEST(DataFolderTest, ASeedIsNeverMadeOverAnother) {
  const auto dir = testDir();
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  const auto file = (dir / "receipt.seed").string();
  auto made = makeSeedFile(file);
  ASSERT_TRUE(made) << made.error().message;
  std::ifstream first(file);
  const std::string before((std::istreambuf_iterator<char>(first)), std::istreambuf_iterator<char>());
  first.close();
  EXPECT_FALSE(makeSeedFile(file)) << "whatever a caller thought, the file is there";
  std::ifstream second(file);
  const std::string after((std::istreambuf_iterator<char>(second)), std::istreambuf_iterator<char>());
  second.close();
  EXPECT_EQ(before, after);
  EXPECT_FALSE(std::filesystem::exists(file + ".new")) << "the staged copy goes";
  std::filesystem::remove_all(dir);
}

#ifndef _WIN32
TEST(DataFolderTest, TheFolderIsTheOwnersAndAnOpenSeedIsRefused) {
  const auto dir = testDir();
  std::filesystem::remove_all(dir);
  {
    auto folder = DataFolder::open(dir.string());
    ASSERT_TRUE(folder) << folder.error().message;
  }
  using std::filesystem::perms;
  EXPECT_EQ(std::filesystem::status(dir).permissions() & (perms::group_all | perms::others_all), perms::none)
      << "the journal's folder is the owner's alone";
  std::filesystem::permissions(dir / "keys" / "receipt.seed", perms::group_read, std::filesystem::perm_options::add);
  auto folder = DataFolder::open(dir.string());
  ASSERT_FALSE(folder);
  EXPECT_NE(folder.error().message.find("chmod 600"), std::string::npos) << folder.error().message;
  std::filesystem::remove_all(dir);
}
#endif

TEST(DataFolderTest, ABadSeedIsRefused) {
  const auto dir = testDir();
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir / "keys");
  std::ofstream(dir / "keys" / "receipt.seed") << "not hex\n";
  std::filesystem::permissions(dir / "keys" / "receipt.seed",
                               std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
  auto folder = DataFolder::open(dir.string());
  ASSERT_FALSE(folder);
  EXPECT_NE(folder.error().message.find("32-byte seed"), std::string::npos) << folder.error().message;
  std::filesystem::remove_all(dir);
}

TEST(DataFolderTest, TheBankOpensAndKeepsItsJournal) {
  const auto dir = testDir();
  std::filesystem::remove_all(dir);
  std::string audience;
  {
    auto folder = DataFolder::open(dir.string());
    ASSERT_TRUE(folder) << folder.error().message;
    auto bank = openBank(config(dir), *folder.value());
    ASSERT_TRUE(bank) << bank.error().message;
    audience = bank.value()->audience();
    EXPECT_EQ(audience, audienceOf(folder.value()->seeds().transport).value());
    Teller teller(std::move(bank.value()), [] { return int64_t{150'000}; });
    const auto described = common::ParseObject(teller.call("describe", "{}").json);
    ASSERT_TRUE(described);
    EXPECT_EQ(described.value().getString("audience"), audience);
    EXPECT_EQ(described.value().getString("period_s"), "100");
    EXPECT_EQ(described.value().getString("cap"), "5000");
    EXPECT_EQ(described.value().getString("hold_max_slots"), "2592000") << "30 days of 1 s slots";
    EXPECT_FALSE(teller.withBank([](pp::bank::engine::Bank& b, int64_t) { return b.book().config().closesByChain; }))
        << "unbound: periods by the clock";
  }
  {
    // Bound to a ledger, a period closes only once its deposits are read.
    auto folder = DataFolder::open(dir.string());
    ASSERT_TRUE(folder) << folder.error().message;
    HostConfig bound = config(dir);
    bound.ledger = LedgerSettings{RELAY, std::string(64, 'a')};
    auto bank = openBank(bound, *folder.value());
    ASSERT_TRUE(bank) << bank.error().message;
    EXPECT_TRUE(bank.value()->book().config().closesByChain);
  }
  // The chain, not the journal, names the ledger account's key: a lost ledger seed is made again (and checked against
  // the series when the binding starts), the others are not.
  std::string ledgerSeed;
  {
    std::filesystem::remove(dir / "keys" / "ledger.seed");
    auto folder = DataFolder::open(dir.string());
    ASSERT_TRUE(folder) << folder.error().message;
    ledgerSeed = folder.value()->seeds().ledger;
    EXPECT_EQ(ledgerSeed.size(), 32u);
  }
  // A journal names the keys: a lost seed is refused, not made again.
  std::filesystem::remove(dir / "keys" / "account.seed");
  auto folder = DataFolder::open(dir.string());
  ASSERT_FALSE(folder);
  EXPECT_NE(folder.error().message.find("restore"), std::string::npos) << folder.error().message;
  std::filesystem::remove_all(dir);
}
