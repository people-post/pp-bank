#include "bank/engine/OwnedLeaf.h"
#include "bank/engine/Periods.h"

#include <gtest/gtest.h>

using namespace pp::bank::engine;
namespace program = pp::ledger::program;
namespace owned = pp::ledger::program::owned;

TEST(Periods, SlotsAndPeriods) {
  program::series::Terms terms;
  terms.startSlot = 10;
  terms.periodSlots = 100;
  const Periods periods(terms, SlotClock{1000, 7000});
  EXPECT_FALSE(periods.periodAt(999));
  EXPECT_FALSE(periods.periodAt(1000 + 9 * 7000));
  EXPECT_EQ(periods.periodAt(1000 + 10 * 7000), 0u);
  EXPECT_EQ(periods.periodAt(1000 + 109 * 7000 + 6999), 0u);
  EXPECT_EQ(periods.periodAt(1000 + 110 * 7000), 1u);
  EXPECT_EQ(periods.startOf(2), 210u);
  EXPECT_FALSE(SlotClock{}.slotAt(5));
}

TEST(OwnedLeaf, StepsOnAPeriod) {
  owned::Ids ids;
  ids.kind = program::Leaf::KIND_CLAIM;
  ids.accountId = std::string(32, '\x01');
  const std::string state(32, '\x02');
  OwnedLeaf leaf(ids, state, 3);
  EXPECT_EQ(leaf.key(), ids.keyFor(owned::saltOf(state)));
  leaf.apply(leaf.creditLeg(40), std::string(32, '\x09'), owned::depositCreditId(1, 1));
  EXPECT_EQ(leaf.amount(), 40u);
  ASSERT_EQ(leaf.credits().size(), 1u);
  EXPECT_FALSE(leaf.contentHash().empty());

  leaf.bringTo(5);
  EXPECT_EQ(leaf.period(), 5u);
  EXPECT_EQ(leaf.state(), owned::stateAfter(state, 2));
  EXPECT_EQ(leaf.key(), owned::chainKeys(ids, state, 3).back());
  EXPECT_EQ(leaf.amount(), 40u);
  EXPECT_EQ(leaf.creditedBefore(), 40u);
  EXPECT_EQ(leaf.debited(), 0u);
  EXPECT_EQ(leaf.lastAuth(), owned::zeros());
  EXPECT_TRUE(leaf.credits().empty());
  EXPECT_EQ(leaf.content(), std::string(32, '\x09'));
  leaf.bringTo(4);
  EXPECT_EQ(leaf.period(), 5u);
}

TEST(OwnedLeaf, ItsDebitedIsARunningTotalAlongTheChain) {
  owned::Ids ids;
  ids.kind = program::Leaf::KIND_CLAIM;
  ids.accountId = std::string(32, '\x01');
  OwnedLeaf leaf(ids, std::string(32, '\x02'), 3);
  leaf.apply(leaf.creditLeg(100), std::string(32, '\x09'), owned::depositCreditId(1, 1));
  pp::bank::contract::Leg debit;
  debit.leafKey = leaf.key();
  debit.delta = -30;
  debit.amountAfter = 70;
  debit.debitedAfter = 30;
  debit.lastAuth = std::string(32, '\x0a');
  const std::string saltThen = leaf.salt();
  leaf.apply(debit, std::string(32, '\x0b'), "", "the authorization, signed");

  // pp-ledger reads a later leaf of the chain below the earlier one's debited, or its floor, as a fault.
  leaf.bringTo(4);
  EXPECT_EQ(leaf.amount(), 70u);
  EXPECT_EQ(leaf.debited(), 30u);
  EXPECT_EQ(leaf.lastAuth(), std::string(32, '\x0a'));
  EXPECT_EQ(leaf.creditedBefore(), 100u) << "the floor: amount + debited at the period before's end";
  EXPECT_TRUE(owned::keepsSumRule(leaf.amount(), leaf.debited(), leaf.creditedBefore(), 0));
  // The owner's say an answer carries: the authorization, and the salt of the key it named, in period 3.
  EXPECT_EQ(leaf.lastAuthorization(), "the authorization, signed");
  EXPECT_EQ(leaf.lastAuthSalt(), saltThen);
  EXPECT_NE(leaf.salt(), saltThen);
  leaf.apply(leaf.creditLeg(5), std::string(32, '\x0c'), owned::depositCreditId(1, 2));
  EXPECT_EQ(leaf.lastAuthorization(), "the authorization, signed") << "a credit keeps it";
}
