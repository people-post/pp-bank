// The ledger link (projects/host DESIGN § 1, § 2) over a scripted chain and a real bank behind a teller: each step
// plans and applies through the teller and reads between; a failed read is counted and tried again; a stop holds.

#include "TestBank.h"
#include "TestChain.h"

#include "bank/contract/Encoding.h"
#include "bank/host/LedgerLink.h"

#include "amp/L1/Types.h"
#include "common/ValueJson.h"
#include "ledger/ledger/AccountIds.h"

#include <gtest/gtest.h>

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

  chain::Roe<chain::ChainStatus> status() override { return view_.status(); }
  chain::Roe<std::vector<Node>> blocks(uint64_t from, size_t limit) override { return view_.blocks(from, limit); }
  chain::Roe<chain::ProvenAccount> account(uint64_t id) override {
    if (down) {
      return pp::RoeErrorBase("the relay is not reached");
    }
    return view_.account(id);
  }
  chain::SendResult send(const std::string& record) override { return view_.send(record); }

private:
  ScriptedView& view_;
};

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

  void SetUp() override {
    removeFiles();
    view.accounts[ledger::AccountIds::ID_GENESIS] = genesisWith(1, 12);
    auto journal = Journal::open(path.string());
    ASSERT_TRUE(journal);
    BankConfig config;
    config.audience = AUDIENCE;
    config.receiptPublicKey = receiptKey.publicKey;
    config.receiptSecretKey = receiptKey.secretKey;
    config.network = "testnet";
    auto opened = Bank::open(config, makeBook(SERIES, true), std::move(journal.value()));
    ASSERT_TRUE(opened) << opened.error().message;
    teller = std::make_unique<Teller>(std::move(opened.value()), [] { return IN_0; });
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
  const LedgerState state = link.step();
  EXPECT_TRUE(state.stop.empty()) << state.stop;
  EXPECT_EQ(state.pending, 1u) << "45 is 5 slots back";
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

TEST_F(LedgerLinkTest, AStopHoldsUntilARestart) {
  LedgerLink link(*teller, flaky);
  vaultAt(50, {to(400, 10)});
  link.step();
  vault::Deposit other = to(400, 10);
  other.sender = 901;
  vaultAt(60, {other, to(300, 20)});
  EXPECT_FALSE(link.step().stop.empty());

  vaultAt(70, {to(400, 10), to(300, 20)});
  const LedgerState state = link.step();
  EXPECT_FALSE(state.stop.empty()) << "the operator restarts it";
  EXPECT_EQ(aliceHas(), 400u) << "nothing moves after a stop";
}

} // namespace
