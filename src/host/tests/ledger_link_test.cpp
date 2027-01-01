// The ledger link (projects/host DESIGN § 1, § 2) over a scripted chain and a real bank behind a teller: each step
// plans and applies through the teller and reads between; a failed read is counted and tried again; a stop holds.

#include "TestBank.h"
#include "TestChain.h"

#include "bank/contract/Encoding.h"
#include "bank/host/LedgerLink.h"
#include "bank/host/StatusPage.h"

#include "amp/L1/Types.h"
#include "common/Logger.h"
#include "common/ValueJson.h"
#include "crypto/MlDsa.h"
#include "ledger/ledger/AccountIds.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Challenge.h"

#include <client.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <set>
#include <stdexcept>

#include <filesystem>

using namespace pp;
using namespace pp::bank::chain::test_chain;
using namespace pp::bank::engine;
using namespace pp::bank::engine::test_bank;
using namespace pp::bank::host;
namespace chain = pp::bank::chain;
namespace vault = pp::ledger::program::vault;
using pp::bank::contract::DepositRefFields;
using pp::bank::contract::OpenFields;
using pp::bank::contract::WithdrawFields;

namespace {

const std::string RELAY = "/ip4/192.0.2.7/udp/4433/adp/" + std::to_string(pp::adp::kWireVersion) + "/p2p/12D3KooWRelay";

const std::string AUDIENCE = "12D3KooWBank";
// Periods of 100 slots of 1 s; 12 slots of finality.
constexpr int64_t IN_0 = 50'000;

/** The scripted chain, or a refused read while `down`. */
class FlakyView final : public chain::ChainView {
public:
  explicit FlakyView(ScriptedView& view) : view_(view) {}
  bool down{false};
  /** Throws from status(), as a bug below the link would. */
  bool throws{false};
  /** Refuses the config read alone, the accounts still read. */
  bool configDown{false};

  chain::Roe<chain::ChainStatus> status() override {
    if (throws) {
      throw std::runtime_error("a bug below the link");
    }
    return view_.status();
  }
  chain::Roe<std::vector<Node>> blocks(uint64_t from, size_t limit) override { return view_.blocks(from, limit); }
  chain::Roe<chain::ChainConfig> config() override {
    if (down || configDown) {
      return pp::RoeErrorBase("the relay is not reached");
    }
    return view_.config();
  }
  chain::Roe<chain::ProvenAccount> account(uint64_t id) override {
    if (down) {
      return pp::RoeErrorBase("the relay is not reached");
    }
    return view_.account(id);
  }
  /** Sends go unanswered (the relay busy), as a record not sent yet. */
  bool unanswered{false};
  chain::SendResult send(const std::string& record) override {
    if (unanswered) {
      return {chain::Sent::Unanswered, "busy"};
    }
    return view_.send(record);
  }

private:
  ScriptedView& view_;
};

/** The bank's ledger key, from a seed of `fill`. */
LedgerKey ledgerKey(uint8_t fill) {
  auto pair = crypto::MlDsa::GenerateKeyPairFromSeed(crypto::ByteVector(32, fill));
  EXPECT_TRUE(pair);
  return LedgerKey{std::string(pair->public_key.begin(), pair->public_key.end()),
                   std::string(pair->secret_key.begin(), pair->secret_key.end()), std::string(32, '\x01')};
}

class LedgerLinkTest : public ::testing::Test {
protected:
  TestChain testChain{1};
  ScriptedView view{testChain};
  FlakyView flaky{view};
  Person receiptKey = person('\x55');
  Person alice = person('\x21');
  std::filesystem::path path =
      std::filesystem::temp_directory_path() /
      (std::string("pp_bank_link_") + ::testing::UnitTest::GetInstance()->current_test_info()->name() + ".sqlite");
  std::unique_ptr<Teller> teller;
  std::string reference;
  /** The teller's clock. */
  int64_t nowMs = IN_0;

  void SetUp() override {
    removeFiles();
    view.chainConfig = chainWith(1, 12);
    auto journal = Journal::open(path.string());
    ASSERT_TRUE(journal);
    BankConfig config;
    config.audience = AUDIENCE;
    config.receiptPublicKey = receiptKey.publicKey;
    config.receiptSecretKey = receiptKey.secretKey;
    config.network = "testnet";
    auto opened = Bank::open(config, makeBook(SERIES, true), std::move(journal.value()));
    ASSERT_TRUE(opened) << opened.error().message;
    teller = std::make_unique<Teller>(std::move(opened.value()), [this] { return nowMs; });
    ASSERT_EQ(send(OpenFields{std::string(1, '\x01') + alice.publicKey, filled('\x31'), ""}).status, 200);
    const auto answer = send(DepositRefFields{filled('\x61')});
    ASSERT_EQ(answer.status, 200);
    reference = *pp::bank::contract::fromBase64Url(*common::ParseObject(answer.json).value().getString("reference"));
  }
  void TearDown() override {
    teller.reset();
    removeFiles();
  }
  void removeFiles() {
    for (const char* suffix : {"", "-wal", "-shm"}) {
      std::filesystem::remove(path.string() + suffix);
    }
  }
  Answer send(pp::bank::contract::CallFields fields) {
    SignedCall c{AUDIENCE, alice.id, std::move(fields), IN_0};
    EXPECT_TRUE(c.sign(alice.secretKey));
    return teller->call(pp::bank::contract::nameOf(c.call()), c.toJson());
  }
  vault::Deposit to(uint64_t amount, uint64_t slot) { return vault::Deposit{900, amount, 0, slot, reference}; }
  void vaultAt(uint64_t slot, const std::vector<vault::Deposit>& ds) { view.accounts[VAULT] = vaultWith(ds, slot); }
  uint64_t aliceHas() {
    return teller->withBank([&](Bank& bank, int64_t) { return bank.book().balances(alice.id, 0).available; });
  }
};

TEST_F(LedgerLinkTest, AStepCreditsTheFinalDepositsThroughTheTeller) {
  LedgerLink link(*teller, flaky, RELAY);
  vaultAt(50, {to(400, 10), to(300, 45)});
  view.state.finalizedSlot = 40;
  const LedgerState state = link.step();
  EXPECT_TRUE(state.stop.empty()) << state.stop;
  EXPECT_EQ(state.pending, 1u) << "45 is past the final block's slot";
  EXPECT_EQ(state.relay, RELAY);
  EXPECT_EQ(aliceHas(), 400u);
  link.step();
  EXPECT_EQ(aliceHas(), 400u) << "once";
}

TEST_F(LedgerLinkTest, AFailedReadIsCountedAndTriedAgain) {
  LedgerLink link(*teller, flaky);
  vaultAt(50, {to(400, 10)});
  flaky.down = true;
  LedgerState state = link.step();
  EXPECT_TRUE(state.stop.empty()) << "a relay not reached is no stop";
  EXPECT_EQ(state.readErrors, 1u);
  EXPECT_NE(state.lastError.find("not reached"), std::string::npos) << state.lastError;
  EXPECT_EQ(aliceHas(), 0u);

  flaky.down = false;
  state = link.step();
  EXPECT_EQ(state.readErrors, 1u);
  EXPECT_EQ(aliceHas(), 400u);
}

TEST_F(LedgerLinkTest, AnExceptionInAStepIsAStopTheStatusShows) {
  LedgerLink link(*teller, flaky);
  vaultAt(50, {to(400, 10)});
  flaky.throws = true;
  LedgerState state = link.step();
  EXPECT_EQ(state.stop, "a step failed: a bug below the link");
  EXPECT_EQ(link.state().stop, state.stop);
  flaky.throws = false;
  EXPECT_FALSE(link.step().stop.empty()) << "the operator restarts it";
  EXPECT_EQ(aliceHas(), 0u);
}

// A final deposit read back changed is a final block rewound: a doubt about the chain, the whole link's stop.
TEST_F(LedgerLinkTest, ARewoundDepositStopsTheWholeLinkUntilARestart) {
  LedgerLink link(*teller, flaky);
  vaultAt(50, {to(400, 10)});
  link.step();
  vault::Deposit other = to(400, 10);
  other.sender = 901;
  vaultAt(60, {other, to(300, 20)});
  EXPECT_NE(link.step().stop.find("final blocks were rewound"), std::string::npos);

  vaultAt(70, {to(400, 10), to(300, 20)});
  const LedgerState state = link.step();
  EXPECT_FALSE(state.stop.empty()) << "the operator restarts it";
  EXPECT_TRUE(state.stopped.empty());
  EXPECT_EQ(aliceHas(), 400u) << "nothing moves after a stop";
}

// A deposit gone from the vault's ring before the bank read it is the deposits' own doubt: they stop, alone.
TEST_F(LedgerLinkTest, ADepositsDoubtStopsTheDepositsUntilARestart) {
  LedgerLink link(*teller, flaky);
  view.accounts[VAULT] = vaultWith({to(400, 10), to(300, 20)}, 50, 1);
  LedgerState state = link.step();
  EXPECT_TRUE(state.stop.empty()) << "the deposits' own doubt, not the chain's: " << state.stop;
  ASSERT_EQ(state.stopped.count("deposits"), 1u);
  EXPECT_NE(state.stopped.at("deposits").find("is gone from"), std::string::npos) << state.stopped.at("deposits");

  vaultAt(70, {to(400, 10), to(300, 20)});
  state = link.step();
  EXPECT_EQ(state.stopped.count("deposits"), 1u) << "the operator restarts it";
  EXPECT_EQ(aliceHas(), 0u) << "nothing moves after a stop";

  // The operator reads it on /status.
  StatusPage page(*teller, &link);
  const auto endpoint = page.start(StatusOptions{"127.0.0.1", 0, "secret"});
  ASSERT_TRUE(endpoint) << endpoint.error().message;
  httplib::Client client("127.0.0.1", std::stoi(endpoint.value().substr(endpoint.value().rfind(':') + 1)));
  auto status = client.Get("/status", httplib::Headers{{"Authorization", "Bearer secret"}});
  ASSERT_TRUE(status);
  const auto body = common::ParseObject(status->body);
  ASSERT_TRUE(body) << status->body;
  const common::Object* ledger = body.value().getObject("ledger");
  ASSERT_NE(ledger, nullptr) << status->body;
  EXPECT_EQ(ledger->getString("stop"), "");
  const common::Object* stopped = ledger->getObject("stopped");
  ASSERT_NE(stopped, nullptr) << status->body;
  EXPECT_EQ(stopped->getString("deposits"), state.stopped.at("deposits"));
  page.stop();
}

/** The link's lines of one level while it lives: added to the shared logger, inert once the test ends. */
struct LogLines : logging::Handler {
  explicit LogLines(logging::Level at = logging::kLevelError) : at(at) {}
  logging::Level at;
  bool on{true};
  std::vector<std::string> lines;
  void emit(logging::Level level, const std::string&, const std::string& message) override {
    if (on && level == at) {
      lines.push_back(message);
    }
  }
};

// A stop carries the node's words: its log line writes them as one line of valid UTF-8, whatever the node sent.
TEST_F(LedgerLinkTest, ANodesWordsInTheLogAreOneCleanLine) {
  auto errors = std::make_shared<LogLines>();
  logging::getLogger("bank.ledger").addHandler(errors);
  LedgerLink link(*teller, flaky);
  vaultAt(50, {to(400, 10)});
  view.state.stop = "the relay says\nstop: none\xFF\xC3";
  ASSERT_FALSE(link.step().stop.empty());
  errors->on = false;
  ASSERT_EQ(errors->lines.size(), 1u);
  const std::string& line = errors->lines.front();
  EXPECT_NE(line.find("the relay says stop: none"), std::string::npos) << line;
  EXPECT_EQ(line.find('\n'), std::string::npos) << line;
  EXPECT_EQ(line.find('\xFF'), std::string::npos) << line;
  EXPECT_EQ(line.find('\xC3'), std::string::npos) << line;
}

// A stop carries the node's words: /status shows them as one line of valid UTF-8, whatever the node sent.
TEST_F(LedgerLinkTest, ANodesWordsOnStatusAreOneCleanLine) {
  LedgerLink link(*teller, flaky);
  vaultAt(50, {to(400, 10)});
  view.state.stop = "the relay says\nstop: none\xFF\xC3";
  ASSERT_FALSE(link.step().stop.empty());

  StatusPage page(*teller, &link);
  const auto endpoint = page.start(StatusOptions{"127.0.0.1", 0, "secret"});
  ASSERT_TRUE(endpoint) << endpoint.error().message;
  httplib::Client client("127.0.0.1", std::stoi(endpoint.value().substr(endpoint.value().rfind(':') + 1)));
  auto status = client.Get("/status", httplib::Headers{{"Authorization", "Bearer secret"}});
  ASSERT_TRUE(status);
  const auto body = common::ParseObject(status->body);
  ASSERT_TRUE(body) << status->body;
  const common::Object* ledger = body.value().getObject("ledger");
  ASSERT_NE(ledger, nullptr) << status->body;
  const auto stop = ledger->getString("stop");
  ASSERT_TRUE(stop);
  EXPECT_NE(stop->find("the relay says"), std::string::npos) << *stop;
  EXPECT_EQ(stop->find('\n'), std::string::npos) << *stop;
  EXPECT_EQ(stop->find('\xFF'), std::string::npos) << *stop;
  EXPECT_EQ(stop->find('\xC3'), std::string::npos) << *stop;
  page.stop();
}

TEST_F(LedgerLinkTest, ADoubtAboutTheChainStopsTheWholeLink) {
  LedgerLink link(*teller, flaky);
  vaultAt(50, {to(400, 10)});
  view.state.stop = "the relay holds an equivocation";
  LedgerState state = link.step();
  EXPECT_EQ(state.stop, "the relay holds an equivocation");
  EXPECT_EQ(aliceHas(), 0u) << "nothing read across it";
  view.state.stop.clear();
  EXPECT_FALSE(link.step().stop.empty()) << "the operator restarts it";
  EXPECT_EQ(aliceHas(), 0u);
}

TEST_F(LedgerLinkTest, ASlotScaleNotTheChainsStopsTheWholeLink) {
  // The book places its clock on 1 s slots from 0 (makeBook); a chain of 2 s slots, or another genesis time, is not
  // its scale: every period would be wrong, so nothing is read across it.
  for (const auto& [what, change] :
       std::vector<std::pair<std::string, std::function<void(pp::bank::chain::ChainConfig&)>>>{
           {"the slot length", [](pp::bank::chain::ChainConfig& c) { c.inForce.slotDuration = 2; }},
           {"the genesis time", [](pp::bank::chain::ChainConfig& c) { c.inForce.genesisTime = 1; }},
           {"a config pending", [](pp::bank::chain::ChainConfig& c) {
              c.pending = ledger::PendingChainConfig{9, c.inForce};
              c.pending->config.slotDuration = 2;
            }}}) {
    view.chainConfig = chainWith(1, 12);
    change(view.chainConfig);
    LedgerLink link(*teller, flaky);
    vaultAt(50, {to(400, 10)});
    view.state.finalizedSlot = 40;
    const LedgerState state = link.step();
    EXPECT_NE(state.stop.find("is not the chain's"), std::string::npos) << what << ": " << state.stop;
    EXPECT_EQ(aliceHas(), 0u) << what << ": nothing read across it";
  }
  // The chain's own scale: the same deposit is credited.
  view.chainConfig = chainWith(1, 12);
  LedgerLink link(*teller, flaky);
  EXPECT_TRUE(link.step().stop.empty());
  EXPECT_EQ(aliceHas(), 400u);
}

TEST_F(LedgerLinkTest, AConfigNotReadRunsNothingAndTheNextStepStillChecksTheScale) {
  // The scale is checked only against a config read; with none, every piece asks for it itself and stops there, so
  // nothing is credited or sent on a scale not checked. The next step that reads a config not the book's stops.
  view.chainConfig = chainWith(2, 12);
  LedgerLink link(*teller, flaky);
  vaultAt(50, {to(400, 10)});
  view.state.finalizedSlot = 40;
  flaky.configDown = true;
  LedgerState state = link.step();
  EXPECT_TRUE(state.stop.empty()) << "a read that fails is no stop: " << state.stop;
  EXPECT_EQ(aliceHas(), 0u) << "nothing credited on a scale not checked";
  EXPECT_TRUE(view.sent.empty());
  flaky.configDown = false;
  state = link.step();
  EXPECT_NE(state.stop.find("is not the chain's"), std::string::npos) << state.stop;
  EXPECT_EQ(aliceHas(), 0u);
  EXPECT_TRUE(view.sent.empty());
}

TEST_F(LedgerLinkTest, AConfigNotReadLeavesEveryPieceUnreadTheFollowerToo) {
  // The follower reads final blocks and journals how far it read: with no config read, it waits too, so no piece of
  // the step reads the ledger on a scale not checked.
  LedgerKey key = ledgerKey(0x5d);
  key.genesisHash = testChain.at(0).hash;
  LedgerLink link(*teller, flaky, RELAY, key);
  view.accounts[SERIES] = seriesWith(seriesTerms(VAULT), 0, {}, 50);
  view.accounts[LEDGER_ACCOUNT] = keyedBy(key.publicKey);
  view.accounts[BOND] = bondWith(50'000);
  testChain.grow(8);
  view.state.tip = view.state.finalized = 8;
  flaky.configDown = true;
  LedgerState state = link.step();
  EXPECT_TRUE(state.stop.empty()) << state.stop;
  EXPECT_EQ(state.readErrors, 1u);
  EXPECT_NE(state.lastError.find("the chain's config"), std::string::npos) << state.lastError;
  EXPECT_EQ(state.followed, 0u) << "the follower waits for the check";
  EXPECT_FALSE(teller->withBank([](Bank& bank, int64_t) { return bank.book().followed().has_value(); }));
  flaky.configDown = false;
  state = link.step();
  EXPECT_EQ(state.followed, 8u) << "checked, it steps on";
}

TEST_F(LedgerLinkTest, WithItsKeyItWaitsForTheSeries) {
  LedgerLink link(*teller, flaky, RELAY, ledgerKey(0x5d));
  vaultAt(50, {to(400, 10)});
  const LedgerState state = link.step();
  EXPECT_TRUE(state.stop.empty()) << state.stop;
  EXPECT_EQ(state.waits, "series 7 is not on the chain yet");
  EXPECT_EQ(state.ledgerAccount, 0u);
  EXPECT_EQ(aliceHas(), 400u) << "the deposits are read all the same";
}

TEST_F(LedgerLinkTest, ASeriesOwnedByAnotherKeyIsAStop) {
  LedgerLink link(*teller, flaky, RELAY, ledgerKey(0x5d));
  vaultAt(50, {to(400, 10)});
  view.accounts[SERIES] = seriesWith(seriesTerms(VAULT), 0, {}, 50);
  view.accounts[LEDGER_ACCOUNT] = keyedBy(ledgerKey(0x5e).publicKey);
  EXPECT_EQ(link.step().stop,
            "series 7's owner, account 1000123, is not the bank's ledger key alone: if "
            "keys/ledger.seed was lost and made anew, restore it");
}

TEST_F(LedgerLinkTest, WithTheSeriesOwnedByItsKeyAClosedPeriodIsCommitted) {
  const LedgerKey key = ledgerKey(0x5d);
  LedgerLink link(*teller, flaky, RELAY, key);
  view.accounts[SERIES] = seriesWith(seriesTerms(VAULT), 0, {}, 50);
  view.accounts[LEDGER_ACCOUNT] = keyedBy(key.publicKey);
  view.accounts[BOND] = bondWith(50'000);
  view.accounts[VAULT] = vaultWith({to(400, 10)}, 50, 16, 400);
  LedgerState state = link.step();
  EXPECT_TRUE(state.stop.empty()) << state.stop;
  EXPECT_EQ(state.ledgerAccount, LEDGER_ACCOUNT);
  EXPECT_EQ(state.waits, "period 0 has not closed");
  EXPECT_EQ(aliceHas(), 400u);
  EXPECT_TRUE(view.sent.empty());

  // In period 1, the vault read past its start: period 0 closes, and its commitment goes out in the same step.
  nowMs = 150'000;
  view.accounts[VAULT] = vaultWith({to(400, 10)}, 120, 16, 400);
  view.accounts[SERIES] = seriesWith(seriesTerms(VAULT), 0, {}, 120);
  state = link.step();
  EXPECT_TRUE(state.stop.empty()) << state.stop;
  EXPECT_EQ(state.readErrors, 0u) << state.lastError;
  EXPECT_EQ(state.recordsPending, 1u);
  ASSERT_EQ(view.sent.size(), 1u);
  const auto commitment = chain::programs::commitmentIn(view.sent[0]);
  ASSERT_TRUE(commitment);
  EXPECT_EQ(commitment.value().period, 0u);
  EXPECT_EQ(commitment.value().total, 400u);
  EXPECT_EQ(commitment.value().deposits, 1u);
}

TEST_F(LedgerLinkTest, FinalBlocksWithNoChallengeAreFollowedInMemory) {
  LedgerKey key = ledgerKey(0x5d);
  key.genesisHash = testChain.at(0).hash;
  LedgerLink link(*teller, flaky, RELAY, key);
  view.accounts[SERIES] = seriesWith(seriesTerms(VAULT), 0, {}, 50);
  view.accounts[LEDGER_ACCOUNT] = keyedBy(key.publicKey);
  view.accounts[BOND] = bondWith(50'000);
  view.accounts[VAULT] = vaultWith({to(400, 10)}, 50, 16, 400);
  link.step();
  const auto journalLast = [&] { return teller->withBank([](Bank& bank, int64_t) { return bank.journal().last(); }); };
  const uint64_t before = journalLast();

  testChain.grow(8);
  view.state.tip = view.state.finalized = 8;
  const LedgerState state = link.step();
  EXPECT_EQ(state.followed, 8u);
  EXPECT_EQ(journalLast(), before) << "journaled with a challenge, or every few thousand blocks";
  EXPECT_FALSE(teller->withBank([](Bank& bank, int64_t) { return bank.book().followed().has_value(); }));
}

TEST_F(LedgerLinkTest, AChallengeInAFinalBlockIsFollowedAndOneItCantAnswerRaised) {
  LedgerKey key = ledgerKey(0x5d);
  key.genesisHash = testChain.at(0).hash;
  LedgerLink link(*teller, flaky, RELAY, key);
  view.accounts[SERIES] = seriesWith(seriesTerms(VAULT), 0, {}, 50);
  view.accounts[LEDGER_ACCOUNT] = keyedBy(key.publicKey);
  view.accounts[BOND] = bondWith(50'000);
  view.accounts[VAULT] = vaultWith({to(400, 10)}, 50, 16, 400);
  // Challenge 77 holds the bank to period 5, which its book never closed.
  namespace challenge = pp::ledger::program::challenge;
  challenge::Terms t;
  t.bond = BOND;
  t.challenger = 555;
  t.opening.kind = challenge::Kind::Included;
  t.opening.statement.domain = "pp-bank:balance";
  t.opening.statement.contentHash = filled('\x07');
  t.commitment.period = 5;
  t.commitment.root = filled('\x08');
  t.statementPeriod = 5;
  t.deadlineSlot = 10'000;
  pp::ledger::ProgramAccount account;
  account.program = pp::ledger::program::BuiltIn::CHALLENGE;
  account.terms = t.encode();
  account.capacity = challenge::capacityNeeded();
  account.storage["state"] = std::string(1, '\0');
  chain::ProvenAccount proven;
  proven.wallet = fundedWallet(100);
  proven.attachment = account.ltsToString();
  view.accounts[77] = proven;
  testChain.grow(2, {programCall(555, BOND, pp::ledger::program::bond::M_CHALLENGE, {77})});
  view.state.tip = view.state.finalized = 2;

  const LedgerState state = link.step();
  EXPECT_TRUE(state.stop.empty()) << state.stop;
  EXPECT_EQ(state.followed, 2u);
  EXPECT_EQ(state.challengesOpen, 1u);
  ASSERT_EQ(state.challengeAlarms.size(), 1u) << state.lastError;
  EXPECT_EQ(state.challengeAlarms.front(), "challenge 77: period 5, which it holds the bank to, is no longer kept");
  EXPECT_TRUE(view.sent.empty());
}

TEST_F(LedgerLinkTest, AnAccountShortOfRentIsToppedUpFromTheLedgerAccountAndShown) {
  LedgerKey key = ledgerKey(0x5d);
  key.genesisHash = testChain.at(0).hash;
  LedgerLink link(*teller, flaky, RELAY, key);
  view.chainConfig = chainRenewingDaily(1, 12);
  view.accounts[SERIES] = seriesWith(seriesTerms(VAULT), 0, {}, 50);
  view.accounts[SERIES].wallet = fundedWallet(0, 0);
  chain::ProvenAccount owner = keyedBy(key.publicKey);
  owner.wallet->mBalances[ledger::AccountIds::ID_GENESIS] = 1'000'000'000'000'000;
  view.accounts[LEDGER_ACCOUNT] = owner;
  view.accounts[BOND] = bondWith(50'000);
  view.accounts[VAULT] = vaultWith({to(400, 10)}, 50, 16, 400);

  const LedgerState state = link.step();
  EXPECT_TRUE(state.stop.empty()) << state.stop;
  EXPECT_EQ(state.readErrors, 0u) << state.lastError;
  ASSERT_EQ(state.rent.size(), 3u);
  EXPECT_EQ(state.ledgerBalance, 1'000'000'000'000'000u);
  ASSERT_FALSE(state.rentAlarms.empty()) << "the series short of what it needs";
  EXPECT_NE(state.rentAlarms.front().find("series"), std::string::npos) << state.rentAlarms.front();
  ASSERT_EQ(view.sent.size(), 1u);
  EXPECT_EQ(state.recordsPending, 1u);
}

TEST_F(LedgerLinkTest, OnceClosingTheLinkSaysWhatTheCloseWaitsFor) {
  LedgerKey key = ledgerKey(0x5d);
  key.genesisHash = testChain.at(0).hash;
  LedgerLink link(*teller, flaky, RELAY, key);
  view.accounts[SERIES] = seriesWith(seriesTerms(VAULT), 0, {}, 50);
  view.accounts[LEDGER_ACCOUNT] = keyedBy(key.publicKey);
  view.accounts[BOND] = bondWith(50'000);
  view.accounts[VAULT] = vaultWith({to(400, 10)}, 50, 16, 400);
  ASSERT_TRUE(teller->withBank([](Bank& bank, int64_t now) { return static_cast<bool>(bank.closing(0, now)); }));

  const LedgerState state = link.step();
  EXPECT_TRUE(state.stop.empty()) << state.stop;
  EXPECT_EQ(state.readErrors, 0u) << state.lastError;
  EXPECT_EQ(state.waits, "period 0's commitment, the final one, is not in a block yet");
  EXPECT_FALSE(state.closed);
}

// From review (projects/ledger DESIGN § 2, "Stop, don't guess"): a piece's own doubt stops that piece alone; the
// follower, the answers and the rent step on, as an unanswered challenge costs the bond.
TEST_F(LedgerLinkTest, AnAnchorsStopLeavesTheFollowerAndTheOtherPiecesStepping) {
  LedgerKey key = ledgerKey(0x5d);
  key.genesisHash = testChain.at(0).hash;
  LedgerLink link(*teller, flaky, RELAY, key);
  // The series' periods are not the book's: the anchor's own stop.
  auto terms = seriesTerms(VAULT);
  terms.periodSlots = 50;
  view.accounts[SERIES] = seriesWith(terms, 0, {}, 50);
  view.accounts[LEDGER_ACCOUNT] = keyedBy(key.publicKey);
  view.accounts[BOND] = bondWith(50'000);
  view.accounts[VAULT] = vaultWith({to(400, 10)}, 50, 16, 400);
  LedgerState state = link.step();
  EXPECT_TRUE(state.stop.empty()) << state.stop;
  ASSERT_EQ(state.stopped.size(), 1u);
  EXPECT_EQ(state.stopped.at("anchor"), "the series' periods, kept commitments or vault are not the book's");

  testChain.grow(8);
  view.state.tip = view.state.finalized = 8;
  state = link.step();
  EXPECT_TRUE(state.stop.empty()) << state.stop;
  EXPECT_EQ(state.followed, 8u) << "the follower steps on";
  EXPECT_EQ(state.rent.size(), 3u) << "the rent is read";
  EXPECT_EQ(state.stopped.size(), 1u);
}

// From review: a bond no longer open before the final commitment (slashed) is the anchor's stop, once, not a read
// failed and tried again every step ahead of the payouts and the close.
TEST_F(LedgerLinkTest, ASlashedBondStopsTheAnchorAloneNotAFailureEveryStep) {
  LedgerKey key = ledgerKey(0x5d);
  key.genesisHash = testChain.at(0).hash;
  LedgerLink link(*teller, flaky, RELAY, key);
  view.accounts[SERIES] = seriesWith(seriesTerms(VAULT), 0, {}, 50);
  view.accounts[LEDGER_ACCOUNT] = keyedBy(key.publicKey);
  chain::ProvenAccount bond = bondWith(50'000);
  pp::ledger::ProgramAccount account;
  ASSERT_TRUE(account.ltsFromString(bond.attachment));
  pp::ledger::program::bond::State slashed;
  slashed.status = pp::ledger::program::bond::Status::Slashed;
  account.storage["state"] = slashed.encode();
  bond.attachment = account.ltsToString();
  view.accounts[BOND] = bond;
  view.accounts[VAULT] = vaultWith({to(400, 10)}, 50, 16, 400);

  LedgerState state = link.step();
  state = link.step();
  EXPECT_TRUE(state.stop.empty()) << state.stop;
  ASSERT_EQ(state.stopped.count("anchor"), 1u) << state.lastError;
  EXPECT_NE(state.stopped.at("anchor").find("is not open before the series' final commitment"), std::string::npos)
      << state.stopped.at("anchor");
  EXPECT_EQ(state.readErrors, 0u) << state.lastError;
}

// From review: a failed read is that piece's alone; the deposits' read failing leaves the answers stepping, as an
// unanswered challenge costs the bond.
TEST_F(LedgerLinkTest, AFailedDepositsReadLeavesTheFollowerStepping) {
  LedgerKey key = ledgerKey(0x5d);
  key.genesisHash = testChain.at(0).hash;
  LedgerLink link(*teller, flaky, RELAY, key);
  view.accounts[SERIES] = seriesWith(seriesTerms(VAULT), 0, {}, 50);
  view.accounts[LEDGER_ACCOUNT] = keyedBy(key.publicKey);
  view.accounts[BOND] = bondWith(50'000);
  testChain.grow(8);
  view.state.tip = view.state.finalized = 8;
  const LedgerState state = link.step();
  EXPECT_TRUE(state.stop.empty()) << state.stop;
  EXPECT_TRUE(state.stopped.empty());
  EXPECT_EQ(state.readErrors, 1u) << "the vault is not there to read";
  EXPECT_EQ(state.followed, 8u) << "the follower steps on";
}

// From review: a rewound read-back after its period closed, its commitment not sent yet, stops every piece; the anchor
// does not commit a period whose deposit the chain no longer shows as the bank credited it.
TEST_F(LedgerLinkTest, ARewoundDepositStopsTheCommitmentOfItsClosedPeriod) {
  LedgerKey key = ledgerKey(0x5d);
  key.genesisHash = testChain.at(0).hash;
  LedgerLink link(*teller, flaky, RELAY, key);
  view.accounts[SERIES] = seriesWith(seriesTerms(VAULT), 0, {}, 50);
  view.accounts[LEDGER_ACCOUNT] = keyedBy(key.publicKey);
  view.accounts[BOND] = bondWith(50'000);
  view.accounts[VAULT] = vaultWith({to(400, 10)}, 50, 16, 400);
  link.step();
  ASSERT_EQ(aliceHas(), 400u);

  // Period 0 closes and its commitment is built, the relay too busy to take it.
  nowMs = 150'000;
  flaky.unanswered = true;
  view.accounts[VAULT] = vaultWith({to(400, 10)}, 120, 16, 400);
  view.accounts[SERIES] = seriesWith(seriesTerms(VAULT), 0, {}, 120);
  LedgerState state = link.step();
  ASSERT_TRUE(state.stop.empty()) << state.stop;
  ASSERT_EQ(state.recordsPending, 1u) << state.waits;
  ASSERT_TRUE(view.sent.empty());

  // Deposit 0 reads back with another sender: a final block rewound.
  flaky.unanswered = false;
  vault::Deposit other = to(400, 10);
  other.sender = 901;
  view.accounts[VAULT] = vaultWith({other}, 130, 16, 400);
  view.accounts[SERIES] = seriesWith(seriesTerms(VAULT), 0, {}, 130);
  state = link.step();
  EXPECT_NE(state.stop.find("final blocks were rewound"), std::string::npos) << state.stop;
  EXPECT_TRUE(view.sent.empty()) << "nothing committed across the doubt";
}

// From review: a commitment of the bank's ledger key with another root than the bank's is another writer under the
// key; every piece signs with it, so the whole link stops.
TEST_F(LedgerLinkTest, AnotherWriterUnderTheLedgerKeyStopsTheWholeLink) {
  LedgerKey key = ledgerKey(0x5d);
  key.genesisHash = testChain.at(0).hash;
  LedgerLink link(*teller, flaky, RELAY, key);
  view.accounts[SERIES] = seriesWith(seriesTerms(VAULT), 0, {}, 50);
  view.accounts[LEDGER_ACCOUNT] = keyedBy(key.publicKey);
  view.accounts[BOND] = bondWith(50'000);
  view.accounts[VAULT] = vaultWith({to(400, 10)}, 50, 16, 400);
  link.step();
  nowMs = 150'000;
  view.accounts[VAULT] = vaultWith({to(400, 10)}, 120, 16, 400);
  view.accounts[SERIES] = seriesWith(seriesTerms(VAULT), 0, {}, 120);
  ASSERT_TRUE(link.step().stop.empty());
  ASSERT_EQ(view.sent.size(), 1u);

  // The series moved past period 0 with a root not the bank's.
  view.accounts[SERIES] = seriesWith(
      seriesTerms(VAULT), 1, {pp::ledger::program::series::Kept{0, std::string(32, 'r'), 0, 0, 0, 0, 140, 140}}, 140);
  const LedgerState state = link.step();
  EXPECT_EQ(state.stop, "period 0 was committed with another root than the bank's");
  EXPECT_TRUE(state.stopped.empty());
}

// DESIGN § 2, "A refusal is a node's word; the stop is the bank's": a commitment the node refuses by name to its
// window's end, while the bank's check passes it, is an alarm the first window and a stop of the anchor the second.
class RefusedByNameTest : public LedgerLinkTest {
protected:
  LedgerKey key = ledgerKey(0x5d);
  const chain::SendResult refused{chain::Sent::Refused, "Transaction refused: Fee below the minimum", true};

  /** Period 0 closed and its commitment sent once, as `link` steps. */
  void committed(LedgerLink& link) {
    view.accounts[SERIES] = seriesWith(seriesTerms(VAULT), 0, {}, 50);
    view.accounts[LEDGER_ACCOUNT] = keyedBy(key.publicKey);
    view.accounts[BOND] = bondWith(50'000);
    view.accounts[VAULT] = vaultWith({to(400, 10)}, 50, 16, 400);
    link.step();
    nowMs = 150'000;
    seriesAt(120);
    ASSERT_TRUE(link.step().stop.empty());
    ASSERT_EQ(view.sent.size(), 1u);
  }
  void seriesAt(uint64_t slot) {
    view.accounts[VAULT] = vaultWith({to(400, 10)}, slot, 16, 400);
    view.accounts[SERIES] = seriesWith(seriesTerms(VAULT), 0, {}, slot);
  }
  /** The commitment's window over at `slot` (one-second slots), the clock past it: steps until it is built again. */
  LedgerState windowEnds(LedgerLink& link, uint64_t slot) {
    nowMs = static_cast<int64_t>(slot) * 1000;
    if (testChain.tip() < slot) {
      testChain.grow(slot);
    }
    view.state.tip = view.state.finalized = slot;
    seriesAt(slot);
    const size_t before = view.sent.size();
    LedgerState state = link.step();
    for (int i = 0; i < 3 && view.sent.size() == before && state.stopped.empty(); ++i) {
      state = link.step();
    }
    return state;
  }
  std::string lastSent() const { return view.sent.empty() ? std::string() : view.sent.back(); }
};

TEST_F(RefusedByNameTest, OneWindowRefusedByNameIsAnAlarmAndTheNextIsSent) {
  key.genesisHash = testChain.at(0).hash;
  LedgerLink link(*teller, flaky, RELAY, key);
  committed(link);
  view.answer = refused; // a node whose clock runs ahead, say: 22 on the last send of a window just ended
  link.step();
  view.answer = chain::SendResult{chain::Sent::Taken, "", false};
  const std::string first = lastSent();
  const LedgerState state = windowEnds(link, 4'000);
  EXPECT_TRUE(state.stopped.empty()) << state.stopped.begin()->second;
  ASSERT_EQ(state.disputes.size(), 1u);
  EXPECT_NE(state.disputes.front().find("Fee below the minimum"), std::string::npos) << state.disputes.front();
  EXPECT_NE(lastSent(), first) << "built again and sent";
}

TEST_F(RefusedByNameTest, TwoWindowsInARowRefusedByNameStopTheAnchorWithTheNodesReason) {
  key.genesisHash = testChain.at(0).hash;
  LedgerLink link(*teller, flaky, RELAY, key);
  committed(link);
  view.answer = refused;
  link.step();
  ASSERT_TRUE(windowEnds(link, 4'000).stopped.empty());
  const size_t sent = view.sent.size();
  const LedgerState state = windowEnds(link, 8'000);
  ASSERT_EQ(state.stopped.count("anchor"), 1u);
  EXPECT_NE(state.stopped.at("anchor").find("Fee below the minimum"), std::string::npos) << state.stopped.at("anchor");
  EXPECT_TRUE(state.stop.empty()) << "the anchor alone";
  EXPECT_EQ(view.sent.size(), sent) << "the third record is not sent";
}

TEST_F(RefusedByNameTest, ARestartBetweenTheWindowsStartsTheCountAgain) {
  key.genesisHash = testChain.at(0).hash;
  {
    LedgerLink link(*teller, flaky, RELAY, key);
    committed(link);
    view.answer = refused;
    link.step();
    ASSERT_EQ(windowEnds(link, 4'000).disputes.size(), 1u);
  }
  // The record built again goes out after the restart, refused by name again to its window's end.
  LedgerLink restarted(*teller, flaky, RELAY, key);
  restarted.step();
  const LedgerState state = windowEnds(restarted, 8'000);
  EXPECT_TRUE(state.stopped.empty()) << "the count is memory: a first window again, not a second";
  EXPECT_EQ(state.disputes.size(), 1u);
}

TEST_F(RefusedByNameTest, AnUnnamedRefusalKeepsTodaysRule) {
  key.genesisHash = testChain.at(0).hash;
  LedgerLink link(*teller, flaky, RELAY, key);
  committed(link);
  view.answer = chain::SendResult{chain::Sent::Refused, "Transaction refused: an older node", false};
  link.step();
  ASSERT_TRUE(windowEnds(link, 4'000).disputes.empty());
  const LedgerState state = windowEnds(link, 8'000);
  EXPECT_TRUE(state.stopped.empty());
  EXPECT_TRUE(state.disputes.empty());
  EXPECT_GT(state.refused, 0u) << "counted and warned of, as today";
}

// A refusal carries the node's words: its log line writes them as one line of valid UTF-8, whatever the node sent.
TEST_F(RefusedByNameTest, ANodesRefusalInTheLogIsOneCleanLine) {
  auto warnings = std::make_shared<LogLines>(logging::Level::WARNING);
  logging::getLogger("bank.ledger").addHandler(warnings);
  key.genesisHash = testChain.at(0).hash;
  LedgerLink link(*teller, flaky, RELAY, key);
  committed(link);
  view.answer = chain::SendResult{chain::Sent::Refused, "Transaction refused:\nan older node\xFF\xC3", false};
  link.step();
  warnings->on = false;
  const std::string prefix = "the ledger refused a record of the bank's: ";
  const auto refusal = std::find_if(warnings->lines.begin(), warnings->lines.end(),
                                    [&](const std::string& line) { return line.find(prefix) != std::string::npos; });
  ASSERT_NE(refusal, warnings->lines.end()) << ::testing::PrintToString(warnings->lines);
  EXPECT_NE(refusal->find("Transaction refused: an older node"), std::string::npos) << *refusal;
  EXPECT_EQ(refusal->find('\n'), std::string::npos) << *refusal;
  EXPECT_EQ(refusal->find('\xFF'), std::string::npos) << *refusal;
  EXPECT_EQ(refusal->find('\xC3'), std::string::npos) << *refusal;
}

TEST_F(RefusedByNameTest, ARecordInABlockClearsTheCount) {
  key.genesisHash = testChain.at(0).hash;
  LedgerLink link(*teller, flaky, RELAY, key);
  committed(link);
  view.answer = refused;
  link.step();
  ASSERT_EQ(windowEnds(link, 4'000).disputes.size(), 1u);
  // The commitment lands: period 0 kept with the bank's root.
  const auto ours = chain::programs::commitmentIn(lastSent());
  ASSERT_TRUE(ours);
  view.answer = chain::SendResult{chain::Sent::Taken, "", false};
  view.accounts[SERIES] =
      seriesWith(seriesTerms(VAULT), 1,
                 {pp::ledger::program::series::Kept{0, ours.value().root, 0, 0, 0, 0, 4'010, 4'010}}, 4'020);
  testChain.grow(4'020);
  view.state.tip = view.state.finalized = 4'020;
  const LedgerState state = link.step();
  EXPECT_TRUE(state.stopped.empty());
  EXPECT_TRUE(state.disputes.empty()) << "settled: the disagreement passed";
}

TEST_F(RefusedByNameTest, AfterAStopTheUnsentRecordIsBuiltAgainOnceRestarted) {
  key.genesisHash = testChain.at(0).hash;
  {
    LedgerLink link(*teller, flaky, RELAY, key);
    committed(link);
    view.answer = refused;
    link.step();
    ASSERT_TRUE(windowEnds(link, 4'000).stopped.empty());
    ASSERT_EQ(windowEnds(link, 8'000).stopped.count("anchor"), 1u);
  }
  // Long after: the record journaled at the stop, never sent, is past its window, dead on a final read and built again.
  view.answer = chain::SendResult{chain::Sent::Taken, "", false};
  LedgerLink restarted(*teller, flaky, RELAY, key);
  const size_t sent = view.sent.size();
  const LedgerState state = windowEnds(restarted, 20'000);
  EXPECT_TRUE(state.stopped.empty());
  ASSERT_EQ(view.sent.size(), sent + 1);
  const auto commitment = chain::programs::commitmentIn(lastSent());
  ASSERT_TRUE(commitment);
  EXPECT_EQ(commitment.value().period, 0u);
}

TEST_F(RefusedByNameTest, TheRentNeverStopsItsDisagreementIsARentAlarm) {
  key.genesisHash = testChain.at(0).hash;
  LedgerLink link(*teller, flaky, RELAY, key);
  view.chainConfig = chainRenewingDaily(1, 12);
  view.accounts[SERIES] = seriesWith(seriesTerms(VAULT), 0, {}, 50);
  view.accounts[SERIES].wallet = fundedWallet(0, 0);
  chain::ProvenAccount owner = keyedBy(key.publicKey);
  owner.wallet->mBalances[ledger::AccountIds::ID_GENESIS] = 1'000'000'000'000'000;
  view.accounts[LEDGER_ACCOUNT] = owner;
  view.accounts[BOND] = bondWith(50'000);
  view.accounts[VAULT] = vaultWith({to(400, 10)}, 50, 16, 400);
  view.answer = refused;
  ASSERT_TRUE(link.step().stop.empty());
  ASSERT_EQ(view.sent.size(), 1u);
  for (const uint64_t slot : {4'000u, 8'000u}) {
    nowMs = static_cast<int64_t>(slot) * 1000;
    testChain.grow(slot);
    view.state.tip = view.state.finalized = slot;
    for (const uint64_t account : {SERIES, BOND, VAULT, LEDGER_ACCOUNT}) {
      view.accounts[account].block = view.accounts[account].slot = slot;
    }
    const size_t before = view.sent.size();
    LedgerState state = link.step();
    for (int i = 0; i < 3 && view.sent.size() == before; ++i) {
      state = link.step();
    }
    EXPECT_TRUE(state.stopped.empty());
    ASSERT_GT(view.sent.size(), before) << "the next top-up is sent";
    const auto refusedAlarm = std::find_if(state.rentAlarms.begin(), state.rentAlarms.end(), [](const std::string& a) {
      return a.find("Fee below the minimum") != std::string::npos;
    });
    EXPECT_NE(refusedAlarm, state.rentAlarms.end()) << "at slot " << slot;
  }
}

TEST_F(RefusedByNameTest, TwoWindowsInARowRefusedByNameStopThePayouts) {
  key.genesisHash = testChain.at(0).hash;
  LedgerLink link(*teller, flaky, RELAY, key);
  view.accounts[1234] = keyedBy("destination");
  view.accounts[SERIES] = seriesWith(seriesTerms(VAULT), 0, {}, 50);
  view.accounts[LEDGER_ACCOUNT] = keyedBy(key.publicKey);
  view.accounts[BOND] = bondWith(50'000);
  view.accounts[VAULT] = vaultWith({to(400, 10)}, 50, 16, 400);
  link.step();
  ASSERT_EQ(aliceHas(), 400u);
  // Alice withdraws 300 to account 1234 in period 0, the fee 3.
  OwnedLeaf leaf = teller->withBank([&](Bank& bank, int64_t) { return bank.book().account(alice.id)->leaf; });
  leaf.bringTo(0);
  const auto withdrew = send(WithdrawFields{
      "w", 300, 1234, authorize(alice, leaf, 303, pp::ledger::program::owned::payoutPurpose(VAULT, 300, 1234))});
  ASSERT_EQ(withdrew.status, 200) << withdrew.json;
  // Period 0 closes and its commitment goes out, then lands: the withdrawal is payable from then on.
  nowMs = 150'000;
  seriesAt(120);
  ASSERT_TRUE(link.step().stop.empty());
  const auto ours = chain::programs::commitmentIn(lastSent());
  ASSERT_TRUE(ours);
  const auto kept = [&](uint64_t slot) {
    view.accounts[VAULT] = vaultWith({to(400, 10)}, slot, 16, 400);
    view.accounts[SERIES] =
        seriesWith(seriesTerms(VAULT), 1,
                   {pp::ledger::program::series::Kept{0, ours.value().root, ours.value().total, ours.value().depth,
                                                      ours.value().lastSequence, ours.value().deposits, 130, 130}},
                   slot);
  };
  testChain.grow(140);
  view.state.tip = view.state.finalized = 140;
  kept(140);
  view.answer = refused;
  const size_t before = view.sent.size();
  LedgerState state = link.step();
  ASSERT_GT(view.sent.size(), before) << "the withdrawal proposed, refused by name";
  // A window on: the steps a death and a rebuild take (the payout's and period 1's commitment both refused by name).
  const auto window = [&](uint64_t slot) {
    nowMs = static_cast<int64_t>(slot) * 1000;
    testChain.grow(slot);
    view.state.tip = view.state.finalized = slot;
    kept(slot);
    LedgerState out = link.step();
    for (int i = 0; i < 3 && out.stopped.count("payouts") == 0; ++i) {
      out = link.step();
    }
    return out;
  };
  state = window(4'000);
  EXPECT_EQ(state.stopped.count("payouts"), 0u);
  const std::vector<std::string> first = state.disputes;
  ASSERT_FALSE(first.empty()) << "the first window: an alarm";
  state = window(8'000);
  ASSERT_EQ(state.stopped.count("payouts"), 1u);
  const std::string& why = state.stopped.at("payouts");
  EXPECT_NE(why.find("Fee below the minimum"), std::string::npos) << why;
  const std::string record = why.substr(0, why.find(" refused"));
  EXPECT_TRUE(std::any_of(first.begin(), first.end(), [&](const std::string& d) { return d.rfind(record, 0) == 0; }))
      << "the payout alarmed the window before: " << record;
}

// Two payouts refused by name to their windows' ends in the same steps: the first stops the payouts, and the other is
// still logged, not lost behind the stop.
TEST_F(RefusedByNameTest, EveryDisagreementIsLoggedAlsoPastTheStop) {
  auto errors = std::make_shared<LogLines>();
  logging::getLogger("bank.ledger").addHandler(errors);
  key.genesisHash = testChain.at(0).hash;
  LedgerLink link(*teller, flaky, RELAY, key);
  view.accounts[1234] = keyedBy("destination");
  view.accounts[SERIES] = seriesWith(seriesTerms(VAULT), 0, {}, 50);
  view.accounts[LEDGER_ACCOUNT] = keyedBy(key.publicKey);
  view.accounts[BOND] = bondWith(50'000);
  view.accounts[VAULT] = vaultWith({to(400, 10)}, 50, 16, 400);
  link.step();
  ASSERT_EQ(aliceHas(), 400u);
  // Alice withdraws 300 and then 50 to account 1234 in period 0, the fee 3 each.
  for (const uint64_t amount : {300u, 50u}) {
    OwnedLeaf leaf = teller->withBank([&](Bank& bank, int64_t) { return bank.book().account(alice.id)->leaf; });
    leaf.bringTo(0);
    const auto withdrew = send(WithdrawFields{
        "w" + std::to_string(amount), amount, 1234,
        authorize(alice, leaf, amount + 3, pp::ledger::program::owned::payoutPurpose(VAULT, amount, 1234))});
    ASSERT_EQ(withdrew.status, 200) << withdrew.json;
  }
  nowMs = 150'000;
  seriesAt(120);
  ASSERT_TRUE(link.step().stop.empty());
  const auto ours = chain::programs::commitmentIn(lastSent());
  ASSERT_TRUE(ours);
  const auto kept = [&](uint64_t slot) {
    view.accounts[VAULT] = vaultWith({to(400, 10)}, slot, 16, 400);
    view.accounts[SERIES] =
        seriesWith(seriesTerms(VAULT), 1,
                   {pp::ledger::program::series::Kept{0, ours.value().root, ours.value().total, ours.value().depth,
                                                      ours.value().lastSequence, ours.value().deposits, 130, 130}},
                   slot);
  };
  testChain.grow(140);
  view.state.tip = view.state.finalized = 140;
  kept(140);
  view.answer = refused;
  link.step();
  const auto window = [&](uint64_t slot) {
    nowMs = static_cast<int64_t>(slot) * 1000;
    testChain.grow(slot);
    view.state.tip = view.state.finalized = slot;
    kept(slot);
    LedgerState out = link.step();
    for (int i = 0; i < 3 && out.stopped.count("payouts") == 0; ++i) {
      out = link.step();
    }
    return out;
  };
  window(4'000);
  const LedgerState state = window(8'000);
  errors->on = false;
  ASSERT_EQ(state.stopped.count("payouts"), 1u);
  std::set<std::string> twice; // the records named refused twice, in any error line
  for (const std::string& line : errors->lines) {
    const size_t at = line.find("record ");
    if (at != std::string::npos && line.find(" twice ") != std::string::npos) {
      twice.insert(line.substr(at, line.find(' ', at + 7) - at));
    }
  }
  EXPECT_EQ(twice.size(), 2u) << "both payouts' second disagreement logged";
}

} // namespace
