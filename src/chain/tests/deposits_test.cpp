// The deposits, read from the proven vault by number (projects/ledger DESIGN § 1, § 2, § 3 case 2): final by the
// slot rule, the due count by the vault's own, a deposit read back changed a stop.

#include "TestChain.h"

#include "bank/chain/Deposits.h"

#include "ledger/ledger/AccountIds.h"

#include <gtest/gtest.h>

using namespace pp;
using namespace pp::bank::chain;
using namespace pp::bank::chain::test_chain;
namespace vault = pp::ledger::program::vault;

namespace {

constexpr uint64_t VAULT = 77;

vault::Deposit deposit(uint64_t sender, uint64_t amount, uint64_t slot, char ref = 'r') {
  return vault::Deposit{sender, amount, 0, slot, std::string(32, ref)};
}

class DepositsTest : public ::testing::Test {
protected:
  TestChain chain{1};
  ScriptedView view{chain};
  Deposits deposits{view, VAULT};

  void SetUp() override {
    // 60 s of finality in 5 s slots: 12 slots.
    view.chainConfig = chainWith(5, 60);
  }
  void vaultAt(uint64_t slot, const std::vector<vault::Deposit>& ds) { view.accounts[VAULT] = vaultWith(ds, slot); }
};

TEST_F(DepositsTest, FinalOnesComeInOrderAndTheRestArePending) {
  vaultAt(100, {deposit(1, 500, 80), deposit(2, 300, 87), deposit(3, 200, 88), deposit(4, 100, 99)});
  view.state.finalizedSlot = 87;
  auto read = deposits.read(DepositsAsk{});
  ASSERT_TRUE(read) << read.error().message;
  EXPECT_TRUE(read.value().stop.empty()) << read.value().stop;
  EXPECT_EQ(read.value().recorded, 4u);
  ASSERT_EQ(read.value().final.size(), 2u) << "the final block's slot is 87: 88 is not final";
  EXPECT_EQ(read.value().final[0], (VaultDeposit{0, 1, 500, 0, 80, std::string(32, 'r')}));
  EXPECT_EQ(read.value().final[1].number, 1u);
  ASSERT_EQ(read.value().pending.size(), 2u);
  EXPECT_EQ(read.value().pending[0].number, 2u);

  DepositsAsk from2;
  from2.from = 2;
  from2.limit = 1;
  auto next = deposits.read(from2);
  ASSERT_TRUE(next);
  EXPECT_TRUE(next.value().final.empty());
  EXPECT_EQ(next.value().pending.size(), 1u) << "the limit counts the pending too";
}

// Final by the chain's own rule (the final block's slot), never by a distance: a lowered finality still carries the
// larger bound in the blocks' `finalAt`, so a distance would credit a deposit a rewind can still undo.
TEST_F(DepositsTest, CreditWaitsForTheFinalBlocksSlotNotADistance) {
  view.chainConfig = chainWith(5, 60);
  vaultAt(100, {deposit(1, 500, 80), deposit(2, 300, 85)});
  view.state.finalizedSlot = 84;
  auto read = deposits.read(DepositsAsk{});
  ASSERT_TRUE(read) << read.error().message;
  ASSERT_EQ(read.value().final.size(), 1u) << "the one at slot 85, 15 slots back and past 12, is not final yet";
  EXPECT_EQ(read.value().final[0].slot, 80u);
  EXPECT_EQ(read.value().pending.size(), 1u);

  view.state.finalizedSlot = 85;
  read = deposits.read(DepositsAsk{});
  ASSERT_TRUE(read);
  EXPECT_EQ(read.value().final.size(), 2u);
}

TEST_F(DepositsTest, ThePeriodsDueCountIsTheVaultsOwn) {
  vaultAt(130, {deposit(1, 500, 80), deposit(2, 300, 87), deposit(3, 200, 95)});
  DepositsAsk ask;
  ask.countedFrom = 0;
  ask.periodStart = 100;
  auto read = deposits.read(ask);
  ASSERT_TRUE(read);
  EXPECT_EQ(read.value().due, std::optional<uint64_t>(2)) << "100 - 87 = 13 > 12; 100 - 95 is not";
  EXPECT_EQ(read.value().final.size(), 3u) << "all final at 130, the third due for the next period";

  // A vault proven before the period started settles nothing.
  vaultAt(99, {deposit(1, 500, 80)});
  auto early = deposits.read(ask);
  ASSERT_TRUE(early);
  EXPECT_FALSE(early.value().due);

  // With a lower finality pending, the count takes it: the chain may count by it at the commitment.
  view.chainConfig = chainWith(5, 60, 30);
  vaultAt(130, {deposit(1, 500, 80), deposit(2, 300, 87), deposit(3, 200, 93)});
  auto lower = deposits.read(ask);
  ASSERT_TRUE(lower);
  EXPECT_EQ(lower.value().due, std::optional<uint64_t>(3)) << "100 - 93 = 7 > 6";
}

TEST_F(DepositsTest, ADepositReadBackChangedIsAStop) {
  HeldDeposit held{0, 1, 80, std::string(32, 'r'), 300, 500};
  DepositsAsk ask;
  ask.from = 1;
  ask.newest = held;

  vaultAt(200, {deposit(1, 500, 80)});
  auto same = deposits.read(ask);
  ASSERT_TRUE(same);
  EXPECT_TRUE(same.value().stop.empty()) << same.value().stop;

  // Its return queued (keeps 300) and paid (left 300): within what the bank's returns name.
  vault::Deposit returned = deposit(1, 300, 80);
  vaultAt(200, {returned});
  ASSERT_TRUE(deposits.read(ask).value().stop.empty());

  for (vault::Deposit changed :
       {deposit(9, 500, 80), deposit(1, 500, 81), deposit(1, 500, 80, 'x'), deposit(1, 200, 80), deposit(1, 600, 80)}) {
    vaultAt(200, {changed});
    auto read = deposits.read(ask);
    ASSERT_TRUE(read);
    EXPECT_NE(read.value().stop.find("final blocks were rewound"), std::string::npos) << read.value().stop;
    EXPECT_TRUE(read.value().everyPiece) << "a doubt about the chain";
  }
  vaultAt(200, {});
  EXPECT_NE(deposits.read(ask).value().stop.find("fewer than deposit 0"), std::string::npos);
  EXPECT_TRUE(deposits.read(ask).value().everyPiece);
}

TEST_F(DepositsTest, WhatTheBankCannotAccountForStopsIt) {
  vault::Deposit returning = deposit(1, 500, 80);
  returning.returning = 100;
  vaultAt(200, {returning});
  EXPECT_NE(deposits.read(DepositsAsk{}).value().stop.find("a return the bank did not make"), std::string::npos);
  EXPECT_TRUE(deposits.read(DepositsAsk{}).value().everyPiece) << "a doubt about the bank's ledger key";

  // Dropped from the ring before the bank read it (the vault never does this to one not counted).
  std::vector<vault::Deposit> many;
  for (uint64_t n = 0; n < 20; ++n) {
    many.push_back(deposit(1, 100, n));
  }
  view.accounts[VAULT] = vaultWith(many, 200, 16);
  EXPECT_NE(deposits.read(DepositsAsk{}).value().stop.find("gone from vault"), std::string::npos);
  EXPECT_FALSE(deposits.read(DepositsAsk{}).value().everyPiece) << "the deposits' own doubt";

  // Not a vault.
  ProvenAccount plain;
  plain.wallet = ledger::Wallet{};
  view.accounts[VAULT] = plain;
  EXPECT_FALSE(deposits.read(DepositsAsk{}));
}

} // namespace
