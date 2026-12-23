// What the bank reads from proven accounts: a program's attachment, and the finality distance from the chain's config.

#include "TestChain.h"

#include "bank/chain/Proven.h"

#include "ledger/chain/Types.h"

#include <gtest/gtest.h>

using namespace pp;
using namespace pp::bank::chain;
using pp::bank::chain::test_chain::chainWith;

namespace {

TEST(ProvenTest, FinalityIsCountedInWholeSlots) {
  auto f = finalityOf(chainWith(5, 61));
  ASSERT_TRUE(f) << f.error().message;
  EXPECT_EQ(f.value(), (Finality{5, 13, 13})) << "ceil(61 / 5)";
  EXPECT_EQ(finalityOf(chainWith(5, 60)).value().creditSlots, 12u);
}

TEST(ProvenTest, WithAChangePendingCreditTakesTheLargerAndTheCountTheSmaller) {
  auto lower = finalityOf(chainWith(5, 60, 30));
  ASSERT_TRUE(lower);
  EXPECT_EQ(lower.value(), (Finality{5, 12, 6}));
  auto higher = finalityOf(chainWith(5, 60, 90));
  ASSERT_TRUE(higher);
  EXPECT_EQ(higher.value(), (Finality{5, 18, 12}));
}

TEST(ProvenTest, AConfigWithoutSlotsOrAPendingOneChangingThemIsSaid) {
  EXPECT_FALSE(finalityOf(chainWith(0, 60)));
  auto changing = chainWith(5, 60, 60);
  changing.pending->config.slotDuration = 6;
  EXPECT_FALSE(finalityOf(changing));
}

TEST(ProvenTest, WhatIsNotThereOrDoesNotReadIsSaid) {
  auto none = programOf(ProvenAccount{});
  ASSERT_TRUE(none);
  EXPECT_FALSE(none.value());
  ProvenAccount garbage;
  garbage.wallet = ledger::Wallet{};
  garbage.attachment = "not a program account";
  EXPECT_FALSE(programOf(garbage));

  ledger::ProgramAccount program;
  program.program = 3;
  program.terms = "terms";
  program.capacity = 64;
  ProvenAccount proven;
  proven.wallet = ledger::Wallet{};
  proven.attachment = program.ltsToString();
  auto read = programOf(proven);
  ASSERT_TRUE(read) << read.error().message;
  ASSERT_TRUE(read.value());
  EXPECT_EQ(*read.value(), program);
}

} // namespace
