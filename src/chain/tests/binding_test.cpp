// The deposits side of the binding (projects/ledger DESIGN § 2) over a scripted chain and a real bank: each final
// deposit accounted for once, in order; a period closed once its due deposits are in; a deposit read back changed, a
// stop that moves nothing.

#include "TestBank.h"
#include "TestChain.h"

#include "bank/chain/Binding.h"
#include "bank/contract/Encoding.h"

#include "common/ValueJson.h"
#include "ledger/ledger/AccountIds.h"

#include <gtest/gtest.h>

#include <filesystem>

using namespace pp;
using namespace pp::bank::chain;
using namespace pp::bank::chain::test_chain;
using namespace pp::bank::engine;
using namespace pp::bank::engine::test_bank;
namespace vault = pp::ledger::program::vault;
using pp::bank::contract::DepositRefFields;
using pp::bank::contract::OpenFields;

namespace {

const std::string AUDIENCE = "12D3KooWBank";
// Periods of 100 slots of 1 s; 12 slots of finality.
constexpr int64_t IN_0 = 50'000;
constexpr int64_t IN_1 = 150'000;
constexpr int64_t IN_2 = 250'000;

class BindingTest : public ::testing::Test {
protected:
  TestChain chain{1};
  ScriptedView view{chain};
  Person receiptKey = person('\x55');
  Person alice = person('\x21');
  std::filesystem::path path =
      std::filesystem::temp_directory_path() /
      (std::string("pp_bank_binding_") + ::testing::UnitTest::GetInstance()->current_test_info()->name() + ".sqlite");
  std::unique_ptr<Bank> bank;
  std::string reference;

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
    bank = std::move(opened.value());
    ASSERT_EQ(send(OpenFields{std::string(1, '\x01') + alice.publicKey, filled('\x31'), ""}, IN_0).status, 200);
    const auto answer = send(DepositRefFields{filled('\x61')}, IN_0);
    ASSERT_EQ(answer.status, 200);
    reference = *pp::bank::contract::fromBase64Url(*common::ParseObject(answer.json).value().getString("reference"));
  }
  void TearDown() override {
    bank.reset();
    removeFiles();
  }
  void removeFiles() {
    for (const char* suffix : {"", "-wal", "-shm"}) {
      std::filesystem::remove(path.string() + suffix);
    }
  }
  Answer send(pp::bank::contract::CallFields fields, int64_t at) {
    SignedCall c{AUDIENCE, alice.id, std::move(fields), at};
    EXPECT_TRUE(c.sign(alice.secretKey));
    return bank->handle(pp::bank::contract::nameOf(c.call()), c.toJson(), at);
  }
  vault::Deposit to(uint64_t amount, uint64_t slot) { return vault::Deposit{900, amount, 0, slot, reference}; }
  void vaultAt(uint64_t slot, const std::vector<vault::Deposit>& ds) { view.accounts[VAULT] = vaultWith(ds, slot); }
  uint64_t aliceHas(uint64_t period) const { return bank->book().balances(alice.id, period).available; }
};

TEST_F(BindingTest, FinalDepositsAreCreditedOnceInOrder) {
  Binding binding(view, VAULT);
  vaultAt(50, {to(400, 10), to(300, 45)});
  view.state.finalizedSlot = 40;
  auto tick = binding.tick(*bank, IN_0);
  ASSERT_TRUE(tick) << tick.error().message;
  EXPECT_TRUE(tick.value().stop.empty()) << tick.value().stop;
  EXPECT_EQ(tick.value().deposits, 1u);
  ASSERT_EQ(tick.value().pending.size(), 1u) << "45 is past the final block's slot";
  EXPECT_EQ(aliceHas(0), 400u);

  auto again = binding.tick(*bank, IN_0);
  ASSERT_TRUE(again);
  EXPECT_EQ(again.value().deposits, 0u) << "once";
  EXPECT_EQ(aliceHas(0), 400u);

  vaultAt(60, {to(400, 10), to(300, 45)});
  view.state.finalizedSlot = 50;
  ASSERT_EQ(binding.tick(*bank, IN_0).value().deposits, 1u);
  EXPECT_EQ(aliceHas(0), 700u);
  EXPECT_EQ(bank->book().depositsFrom(), 2u);
}

TEST_F(BindingTest, APeriodClosesOnceItsDueDepositsAreIn) {
  Binding binding(view, VAULT);
  vaultAt(150, {to(400, 10), to(300, 95), to(200, 130)});
  auto tick = binding.tick(*bank, IN_1);
  ASSERT_TRUE(tick) << tick.error().message;
  EXPECT_EQ(tick.value().deposits, 3u);
  EXPECT_EQ(tick.value().closed, std::optional<uint64_t>(0)) << "none was due before period 0";
  EXPECT_EQ(aliceHas(0), 900u) << "credited in period 0, where the book was";
  EXPECT_EQ(bank->book().closedDeposits(0), std::optional<uint64_t>(3));

  // Period 1 closes from a read at or after its start (slot 100): only deposit 0 is due before it (100 - 95 is not
  // past 12), and all three are accounted for, so its commitment counts 3.
  vaultAt(250, {to(400, 10), to(300, 95), to(200, 130)});
  auto next = binding.tick(*bank, IN_2);
  ASSERT_TRUE(next);
  EXPECT_EQ(next.value().closed, std::optional<uint64_t>(1));
  EXPECT_EQ(bank->book().closedDeposits(1), std::optional<uint64_t>(3));
}

TEST_F(BindingTest, ADepositReadBackChangedStopsIt) {
  Binding binding(view, VAULT);
  vaultAt(50, {to(400, 10)});
  ASSERT_EQ(binding.tick(*bank, IN_0).value().deposits, 1u);
  vault::Deposit other = to(400, 10);
  other.sender = 901;
  vaultAt(60, {other, to(300, 20)});
  auto tick = binding.tick(*bank, IN_0);
  ASSERT_TRUE(tick);
  EXPECT_NE(tick.value().stop.find("final blocks were rewound"), std::string::npos) << tick.value().stop;
  EXPECT_TRUE(tick.value().everyPiece);
  EXPECT_EQ(tick.value().deposits, 0u) << "nothing moves across a stop";
  EXPECT_EQ(aliceHas(0), 400u);
}

TEST_F(BindingTest, AReadAppliedFromAStalePlanStops) {
  Binding binding(view, VAULT);
  vaultAt(50, {to(400, 10)});
  const DepositsAsk ask = Binding::plan(bank->book(), IN_0);
  auto read = binding.read(ask);
  ASSERT_TRUE(read) << read.error().message;
  ASSERT_EQ(Binding::apply(*bank, ask, read.value(), IN_0).value().deposits, 1u);

  auto twice = Binding::apply(*bank, ask, read.value(), IN_0);
  ASSERT_TRUE(twice);
  EXPECT_NE(twice.value().stop.find("the read was from 0"), std::string::npos) << twice.value().stop;
  EXPECT_EQ(twice.value().deposits, 0u);
  EXPECT_EQ(aliceHas(0), 400u) << "credited once";
}

} // namespace
