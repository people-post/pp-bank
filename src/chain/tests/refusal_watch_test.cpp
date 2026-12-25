#include "bank/chain/RefusalWatch.h"

#include <gtest/gtest.h>

using namespace pp::bank;
using namespace pp::bank::chain;

namespace {

using Outcome = engine::SettledEffect::Outcome;

engine::RecordEffect record(uint64_t id, const std::string& bytes = "bytes") {
  engine::RecordEffect out;
  out.id = id;
  out.bytes = bytes;
  return out;
}

const SendResult REFUSED_BY_NAME{Sent::Refused, "Transaction refused: Insufficient balance", true};
const SendResult REFUSED_UNNAMED{Sent::Refused, "Transaction refused: something", false};
const SendResult TAKEN{Sent::Taken, "", false};
const SendResult UNANSWERED{Sent::Unanswered, "timed out", false};

/** One window of record `id`: sent with `answer`, settled dead, and its piece's next step building it again. */
std::vector<Disputed> windowEnds(RefusalWatch& watch, uint64_t id, const SendResult& answer) {
  watch.sent({record(id)}, {answer});
  watch.stepped();
  watch.settled({Settle{id, Outcome::Dead, 0}});
  const auto settling = watch.rebuilt({});
  watch.stepped();
  EXPECT_TRUE(settling.empty());
  return watch.rebuilt({record(id, "rebuilt")});
}

} // namespace

TEST(RefusalWatchTest, TheFirstDisagreementIsAnAlarmTheSecondAStop) {
  RefusalWatch watch;
  auto first = windowEnds(watch, 7, REFUSED_BY_NAME);
  ASSERT_EQ(first.size(), 1u);
  EXPECT_FALSE(first.front().second);
  EXPECT_NE(first.front().why.find("Insufficient balance"), std::string::npos) << first.front().why;
  ASSERT_EQ(watch.alarms().size(), 1u);
  watch.stepped();

  auto second = windowEnds(watch, 7, REFUSED_BY_NAME);
  ASSERT_EQ(second.size(), 1u);
  EXPECT_TRUE(second.front().second) << "the same record refused by name two windows in a row";
}

TEST(RefusalWatchTest, ADisagreementThatPassesNeverStops) {
  RefusalWatch watch;
  ASSERT_EQ(windowEnds(watch, 7, REFUSED_BY_NAME).size(), 1u);
  watch.stepped();
  watch.sent({record(7, "rebuilt")}, {TAKEN});
  watch.settled({Settle{7, Outcome::Included, 12}});
  EXPECT_TRUE(watch.alarms().empty()) << "landed: the alarm ends";
  watch.stepped();
  auto later = windowEnds(watch, 7, REFUSED_BY_NAME);
  ASSERT_EQ(later.size(), 1u);
  EXPECT_FALSE(later.front().second) << "a first disagreement again, not a second";
}

TEST(RefusalWatchTest, OnlyANamedLastAnswerCounts) {
  for (const SendResult& last : {REFUSED_UNNAMED, TAKEN, UNANSWERED}) {
    RefusalWatch watch;
    watch.sent({record(7)}, {REFUSED_BY_NAME});
    EXPECT_TRUE(windowEnds(watch, 7, last).empty()) << last.message;
    EXPECT_TRUE(watch.alarms().empty());
  }
}

TEST(RefusalWatchTest, ARecordTheBanksCheckDoesNotBuildAgainEndsTheDisagreement) {
  RefusalWatch watch;
  ASSERT_EQ(windowEnds(watch, 7, REFUSED_BY_NAME).size(), 1u);
  watch.stepped();
  // The second window: refused by name and dead, but the piece's own check refuses the next (the fee, say).
  watch.sent({record(7, "rebuilt")}, {REFUSED_BY_NAME});
  watch.settled({Settle{7, Outcome::Dead, 0}});
  EXPECT_TRUE(watch.rebuilt({}).empty());
  watch.stepped();
  EXPECT_TRUE(watch.rebuilt({}).empty());
  watch.stepped();
  EXPECT_TRUE(watch.alarms().empty()) << "the bank's own check judged";
  // Built once the operator paid in: no disagreement is left to count.
  EXPECT_TRUE(watch.rebuilt({record(7, "paid in")}).empty());
}

TEST(RefusalWatchTest, ANodesReasonIsKeptShort) {
  RefusalWatch watch;
  const SendResult longWinded{Sent::Refused, std::string(5'000, 'x'), true};
  auto first = windowEnds(watch, 7, longWinded);
  ASSERT_EQ(first.size(), 1u);
  EXPECT_LT(first.front().why.size(), RefusalWatch::REASON_BYTES + 200) << "outside text, cut";
}

TEST(RefusalWatchTest, ANodesReasonIsOneLineCutBetweenCharacters) {
  RefusalWatch watch;
  // A two-byte character across the cut, then a line of the node's own making and a byte that is no UTF-8.
  const std::string said = std::string(RefusalWatch::REASON_BYTES - 1, 'x') + "\xC3\xA9";
  auto cut = windowEnds(watch, 7, SendResult{Sent::Refused, said, true});
  ASSERT_EQ(cut.size(), 1u);
  EXPECT_EQ(cut.front().why.find('\xC3'), std::string::npos) << "no half of a character";
  watch.stepped();

  auto forged = windowEnds(watch, 8, SendResult{Sent::Refused, "no\nrecord 9 settled\xFF", true});
  ASSERT_EQ(forged.size(), 1u);
  EXPECT_EQ(forged.front().why.find('\n'), std::string::npos) << forged.front().why;
  EXPECT_EQ(forged.front().why.find('\xFF'), std::string::npos) << forged.front().why;
}
