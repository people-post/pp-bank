#include "bank/contract/Journal.h"

#include <gtest/gtest.h>

using namespace pp::bank::contract;

namespace {

Leg legOf(char fill, int64_t delta) {
  return Leg{std::string(33, fill), delta, 500, 100, std::string(32, '\x09')};
}

Entry entryOf(std::vector<Leg> legs) {
  Entry entry;
  entry.seq = 3;
  entry.prevHash = std::string(32, '\x01');
  entry.kind = EntryKind::Transfer;
  for (const auto& leg : legs) {
    entry.legHashes.push_back(leg.hash());
  }
  entry.key = "k-1";
  entry.timeMs = 1766361600000;
  return entry;
}

} // namespace

TEST(Journal, LegRoundTrips) {
  const auto leg = legOf('\x02', -250);
  auto read = Leg::decode(leg.encode());
  ASSERT_TRUE(read);
  EXPECT_EQ(read->delta, -250);
  EXPECT_EQ(read->hash(), leg.hash());
  EXPECT_FALSE(Leg::decode(leg.encode() + "x"));
}

TEST(Journal, EntryRoundTrips) {
  const auto entry = entryOf({legOf('\x02', -250), legOf('\x03', 250)});
  ASSERT_TRUE(entry.checkShape());
  auto read = Entry::decode(entry.body());
  ASSERT_TRUE(read);
  EXPECT_EQ(read->hash(), entry.hash());
  EXPECT_EQ(read->key, "k-1");
}

TEST(Journal, LegsFitTheKind) {
  auto payout = entryOf({});
  payout.kind = EntryKind::PayoutPaid;
  EXPECT_TRUE(payout.checkShape());
  payout.legHashes.push_back(std::string(32, '\0'));
  EXPECT_FALSE(payout.checkShape());
  auto transfer = entryOf({});
  EXPECT_FALSE(transfer.checkShape());
  transfer.seq = 0;
  EXPECT_FALSE(transfer.checkShape());
}

TEST(Journal, RefusesUnknownKind) {
  auto body = entryOf({legOf('\x02', 1)}).body();
  body[40] = 14; // the kind byte follows seq and prev_hash
  EXPECT_FALSE(Entry::decode(body));
}
