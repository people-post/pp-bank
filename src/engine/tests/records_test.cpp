// The records the bank sends (projects/ledger DESIGN § 2): ids derived from what they are for, journaled before the
// first send, settled once.

#include "TestBank.h"

#include "bank/engine/Effects.h"
#include "bank/engine/Journal.h"
#include "bank/engine/Records.h"

#include <gtest/gtest.h>

#include <set>

using namespace pp;
using namespace pp::bank::engine;
using namespace pp::bank::engine::test_bank;

namespace {

TEST(RecordsTest, AnIdComesFromWhatTheRecordIsFor) {
  EXPECT_EQ(recordId(RecordKind::Commit, objectOf(7)), recordId(RecordKind::Commit, objectOf(7)));
  // Another period, another kind for the same number: another id.
  std::set<uint64_t> ids;
  for (auto kind : {RecordKind::Commit, RecordKind::Return, RecordKind::Answer, RecordKind::Setup}) {
    for (uint64_t n : {0, 1, 7}) {
      const uint64_t id = recordId(kind, objectOf(n));
      EXPECT_NE(id, 0u) << "0 turns the chain's checks off";
      ids.insert(id);
    }
  }
  EXPECT_EQ(ids.size(), 12u);
}

TEST(RecordsTest, ARecordIsSentOnceAndSettledOnce) {
  Book book = makeBook();
  auto first = book.decideRecord(RecordKind::Commit, objectOf(3), "signed bytes", 1'000);
  ASSERT_TRUE(first) << first.error().message;
  EXPECT_EQ(first.value().id, recordId(RecordKind::Commit, objectOf(3)));
  book.apply(first.value());
  ASSERT_EQ(book.pendingRecords().size(), 1u);

  // Pending: never rebuilt beside itself, whatever the bytes.
  EXPECT_FALSE(book.decideRecord(RecordKind::Commit, objectOf(3), "other bytes", 2'000));
  // Another period's goes.
  EXPECT_TRUE(book.decideRecord(RecordKind::Commit, objectOf(4), "signed bytes", 1'000));

  // Dead (its window past): a new one may go, with the same id.
  auto dead = book.decideSettled(first.value().id, SettledEffect::Outcome::Dead, 99);
  ASSERT_TRUE(dead);
  EXPECT_EQ(dead.value().height, 0u);
  book.apply(dead.value());
  EXPECT_TRUE(book.pendingRecords().empty());
  EXPECT_FALSE(book.includedAt(first.value().id));
  auto again = book.decideRecord(RecordKind::Commit, objectOf(3), "signed again", 3'000);
  ASSERT_TRUE(again);
  EXPECT_EQ(again.value().id, first.value().id);
  book.apply(again.value());

  // In a block: done, and never sent again.
  auto in = book.decideSettled(again.value().id, SettledEffect::Outcome::Included, 120);
  ASSERT_TRUE(in);
  book.apply(in.value());
  EXPECT_EQ(book.includedAt(again.value().id), std::optional<uint64_t>(120));
  EXPECT_FALSE(book.decideRecord(RecordKind::Commit, objectOf(3), "signed bytes", 4'000));
  EXPECT_FALSE(book.decideSettled(again.value().id, SettledEffect::Outcome::Included, 121)) << "settled once";
}

TEST(RecordsTest, ARecordNeedsItsBytesAndWindow) {
  Book book = makeBook();
  EXPECT_FALSE(book.decideRecord(RecordKind::Return, objectOf(1), "", 1'000));
  EXPECT_FALSE(book.decideRecord(RecordKind::Return, objectOf(1), "bytes", 0));
}

TEST(RecordsTest, RecordsAreJournaledAndReplayed) {
  Book book = makeBook();
  auto sent = book.decideRecord(RecordKind::Return, objectOf(9), std::string("\x00\x01 signed", 9), 5'000);
  ASSERT_TRUE(sent);
  auto other = book.decideRecord(RecordKind::Answer, objectOf(1u << 30), "answer bytes", 6'000);
  ASSERT_TRUE(other);
  book.apply(sent.value());
  book.apply(other.value());
  auto settled = book.decideSettled(other.value().id, SettledEffect::Outcome::Included, 44);
  ASSERT_TRUE(settled);

  auto journal = Journal::open(":memory:");
  ASSERT_TRUE(journal);
  for (const Effect& effect : {Effect(sent.value()), Effect(other.value()), Effect(settled.value())}) {
    const std::string bytes = encodeEffect(effect);
    auto decoded = decodeEffect(bytes);
    ASSERT_TRUE(decoded) << decoded.error().message;
    EXPECT_EQ(decoded.value(), effect);
    ASSERT_TRUE(journal.value()->append(effect));
  }

  Book replayed = makeBook();
  ASSERT_TRUE(journal.value()->replay(replayed));
  ASSERT_EQ(replayed.pendingRecords().size(), 1u);
  EXPECT_EQ(replayed.pendingRecords().at(sent.value().id), sent.value()) << "the same bytes, to send again";
  EXPECT_EQ(replayed.includedAt(other.value().id), std::optional<uint64_t>(44));
}

TEST(RecordsTest, ARecordEffectWithAnotherIdIsRefused) {
  RecordEffect forged{RecordKind::Commit, objectOf(3), recordId(RecordKind::Commit, objectOf(4)), "bytes", 1'000};
  EXPECT_FALSE(decodeEffect(encodeEffect(forged)));
}

} // namespace
