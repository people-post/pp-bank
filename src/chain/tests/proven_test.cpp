// What the bank reads from proven accounts: a program's attachment, and the finality distance from the chain's config.

#include "bank/chain/Proven.h"

#include "ledger/chain/Types.h"

#include <gtest/gtest.h>

using namespace pp;
using namespace pp::bank::chain;

namespace {

ProvenAccount genesisWith(uint64_t slotDuration, uint64_t finalitySeconds, std::optional<uint64_t> pending = {}) {
  ledger::GenesisAccountMeta meta;
  meta.config.slotDuration = slotDuration;
  meta.config.finalitySeconds = finalitySeconds;
  if (pending) {
    meta.hasPending = true;
    meta.pending.activationEpoch = 9;
    meta.pending.config = meta.config;
    meta.pending.config.finalitySeconds = *pending;
  }
  ProvenAccount account;
  account.wallet = ledger::Wallet{};
  account.attachment = meta.ltsToString();
  return account;
}

TEST(ProvenTest, FinalityIsCountedInWholeSlots) {
  auto f = finalityOf(genesisWith(5, 61));
  ASSERT_TRUE(f) << f.error().message;
  EXPECT_EQ(f.value(), (Finality{5, 13, 13})) << "ceil(61 / 5)";
  EXPECT_EQ(finalityOf(genesisWith(5, 60)).value().creditSlots, 12u);
}

TEST(ProvenTest, WithAChangePendingCreditTakesTheLargerAndTheCountTheSmaller) {
  auto lower = finalityOf(genesisWith(5, 60, 30));
  ASSERT_TRUE(lower);
  EXPECT_EQ(lower.value(), (Finality{5, 12, 6}));
  auto higher = finalityOf(genesisWith(5, 60, 90));
  ASSERT_TRUE(higher);
  EXPECT_EQ(higher.value(), (Finality{5, 18, 12}));
}

TEST(ProvenTest, WhatIsNotThereOrDoesNotReadIsSaid) {
  EXPECT_FALSE(finalityOf(ProvenAccount{}));
  ProvenAccount garbage;
  garbage.wallet = ledger::Wallet{};
  garbage.attachment = "not a config";
  EXPECT_FALSE(finalityOf(garbage));
  EXPECT_FALSE(finalityOf(genesisWith(0, 60)));

  auto none = programOf(ProvenAccount{});
  ASSERT_TRUE(none);
  EXPECT_FALSE(none.value());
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
