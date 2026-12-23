#include "TestBank.h"

#include "bank/engine/Effects.h"
#include "bank/engine/Journal.h"

#include "ledger/program/Bytes.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <filesystem>

using namespace pp;
using namespace pp::bank::engine;
using namespace pp::bank::engine::test_bank;
using pp::bank::contract::OpenFields;
using pp::bank::contract::TransferFields;

namespace {

/** A book with Alice and Bob opened, a deposit and a transfer, each effect in `effects`. */
std::vector<Effect> someEffects() {
  Book book = makeBook();
  std::vector<Effect> effects;
  const auto take = [&](Effect effect) {
    book.apply(effect);
    effects.push_back(std::move(effect));
  };
  const auto alice = person('\x21');
  const auto bob = person('\x22');
  for (const auto* who : {&alice, &bob}) {
    auto open = book.decideOpen(
        call(*who, OpenFields{std::string(1, '\x01') + who->publicKey, filled(who->publicKey[0]), ""}), 0);
    EXPECT_TRUE(open);
    take(open.value());
  }
  auto deposit = book.decideDeposit(alice.id, 1, 1000, 10);
  EXPECT_TRUE(deposit);
  take(deposit.value());
  const auto leaf = book.account(alice.id)->leaf;
  auto transfer = book.decideEntry(
      call(alice, TransferFields{"t", bob.id, 100, filled('\x61'),
                                 authorize(alice, leaf, 102,
                                           owned::creditPurposeToClaim(bob.id.bytes(), 100, filled('\x61')))}),
      20);
  EXPECT_TRUE(transfer);
  auto effect = transfer.value();
  effect.legs.front().statement = "signed";
  take(effect);
  return effects;
}

} // namespace

TEST(Effects, RoundTrip) {
  for (const auto& effect : someEffects()) {
    auto decoded = decodeEffect(encodeEffect(effect));
    ASSERT_TRUE(decoded) << decoded.error().message;
    EXPECT_EQ(decoded.value(), effect);
  }
  EXPECT_FALSE(decodeEffect(""));
  EXPECT_FALSE(decodeEffect(std::string(1, '\x03')));
  auto bytes = encodeEffect(someEffects().back());
  EXPECT_FALSE(decodeEffect(bytes + "x"));
  EXPECT_FALSE(decodeEffect(bytes.substr(0, bytes.size() - 1)));
}

TEST(Effects, AnEntryAsVersionZeroJournaledItReadsWithoutAuthorizations) {
  // pp-bank v0.1.0's entry: kind 2, each leg without the authorization it applied.
  auto effect = std::get<EntryEffect>(someEffects().back());
  ASSERT_FALSE(effect.legs.front().authorization.empty()) << "a debit keeps it now";
  const auto account = [](pp::ledger::program::Writer& w, const std::optional<AccountId>& id) {
    w.u8(id ? 1 : 0);
    if (id) {
      w.lenBytes(id->bytes());
    }
  };
  pp::ledger::program::Writer w;
  w.u8(2).lenBytes(effect.entry.body()).u64(effect.period).u32(static_cast<uint32_t>(effect.legs.size()));
  for (const auto& leg : effect.legs) {
    w.u8(static_cast<uint8_t>(leg.leaf.kind)).lenBytes(leg.leaf.account).u64(leg.leaf.hold);
    w.lenBytes(leg.leg.encode()).lenBytes(leg.creditId).lenBytes(leg.statement);
  }
  account(w, effect.caller);
  w.lenBytes(effect.callHash).u8(0).u8(0);
  account(w, effect.payer);
  account(w, effect.payee);
  w.u64(effect.credited).u64(effect.refundOf).u64(effect.payoutAmount).u64(effect.payoutDestination);
  auto decoded = decodeEffect(w.take());
  ASSERT_TRUE(decoded) << decoded.error().message;
  for (auto& leg : effect.legs) {
    leg.authorization.clear();
  }
  EXPECT_EQ(decoded.value(), Effect(effect));
}

TEST(Effects, AWithdrawalHeldRoundTrips) {
  const Effect held(WithdrawnEffect{7, 3});
  EXPECT_EQ(decodeEffect(encodeEffect(held)).value(), held);
  EXPECT_FALSE(decodeEffect(encodeEffect(Effect(WithdrawnEffect{0, 3})))) << "no entry 0";
}

TEST(Effects, AFollowerStepAndAnEndedChallengeRoundTrip) {
  const Effect step(FollowedEffect{40, std::string(32, '\x07'), {91, 92}});
  EXPECT_EQ(decodeEffect(encodeEffect(step)).value(), step);
  const Effect quiet(FollowedEffect{41, std::string(32, '\x08'), {}});
  EXPECT_EQ(decodeEffect(encodeEffect(quiet)).value(), quiet);
  EXPECT_FALSE(decodeEffect(encodeEffect(Effect(FollowedEffect{42, "", {}})))) << "a step names its block";
  const Effect ended(ChallengeEndedEffect{91});
  EXPECT_EQ(decodeEffect(encodeEffect(ended)).value(), ended);
  const Effect closing(ClosingEffect{12});
  EXPECT_EQ(decodeEffect(encodeEffect(closing)).value(), closing);
}

TEST(Journal, AppendsReadsAndReplays) {
  auto journal = Journal::open(":memory:");
  ASSERT_TRUE(journal) << journal.error().message;
  const auto effects = someEffects();
  for (const auto& effect : effects) {
    ASSERT_TRUE((*journal)->append(effect));
  }
  EXPECT_EQ((*journal)->last(), effects.size());
  auto entry = (*journal)->entry(2);
  ASSERT_TRUE(entry && entry->has_value());
  EXPECT_EQ(Effect(**entry), effects.back());
  EXPECT_FALSE((*journal)->entry(3)->has_value());

  auto tail = (*journal)->after(2, 10);
  ASSERT_TRUE(tail);
  ASSERT_EQ(tail->size(), 2u);
  EXPECT_EQ(tail->front().first, 3u);

  Book replayed = makeBook();
  ASSERT_TRUE((*journal)->replay(replayed));
  Book direct = makeBook();
  for (const auto& effect : effects) {
    direct.apply(effect);
  }
  EXPECT_EQ(replayed.headHash(), direct.headHash());
  EXPECT_EQ(replayed.bankLeaf(), direct.bankLeaf());
}

TEST(Journal, AStandbyTakesRecordsInOrder) {
  auto primary = Journal::open(":memory:");
  auto standby = Journal::open(":memory:");
  ASSERT_TRUE(primary && standby);
  for (const auto& effect : someEffects()) {
    ASSERT_TRUE((*primary)->append(effect));
  }
  auto records = (*primary)->after(0, 100);
  ASSERT_TRUE(records);
  EXPECT_FALSE((*standby)->appendRecord(2, records->at(1).second));
  EXPECT_FALSE((*standby)->appendRecord(1, "not a record"));
  for (const auto& [position, record] : records.value()) {
    ASSERT_TRUE((*standby)->appendRecord(position, record));
  }
  EXPECT_EQ((*standby)->last(), (*primary)->last());
  EXPECT_TRUE((*standby)->entry(2)->has_value());
}

TEST(Journal, LastsOnDisk) {
  const auto path = std::filesystem::temp_directory_path() / "pp_bank_journal_lasts_on_disk.sqlite";
  std::filesystem::remove(path);
  {
    auto journal = Journal::open(path.string());
    ASSERT_TRUE(journal);
    for (const auto& effect : someEffects()) {
      ASSERT_TRUE((*journal)->append(effect));
    }
  }
  auto reopened = Journal::open(path.string());
  ASSERT_TRUE(reopened);
  EXPECT_EQ((*reopened)->last(), 4u);
  reopened->reset();
  for (const char* suffix : {"", "-wal", "-shm"}) {
    std::filesystem::remove(path.string() + suffix);
  }
}
