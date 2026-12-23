// The checked hashes under a signed tip (projects/ledger DESIGN § 2, "Proven reads for money"): a new tip joins the run
// by reading only what is new, a rewind replaces what is above the meeting point, and a block that is not what its
// hash says is never taken, nor one whose records are not the ones its header commits.

#include "TestChain.h"

#include "bank/chain/LinkedRun.h"

#include <gtest/gtest.h>

using namespace pp;
using namespace pp::bank::chain;
using Node = ledger::Ledger::ChainNode;
namespace test_chain = pp::bank::chain::test_chain;

namespace {

/** The test chain, counting the blocks read. */
class Relay : public test_chain::TestChain {
public:
  using TestChain::TestChain;

  const std::string& hash(uint64_t h) const { return at(h).hash; }

  LinkedRun::Fetch fetch() {
    return [this](uint64_t h) -> pp::bank::chain::Roe<Node> {
      ++reads;
      if (h > tip()) {
        return RoeErrorBase("no block");
      }
      return at(h);
    };
  }

  int reads{0};
};

TEST(LinkedRunTest, ATipIsJoinedByReadingOnlyWhatIsNew) {
  Relay relay(20);
  LinkedRun run(relay.fetch());
  ASSERT_TRUE(run.cover(5, relay.tip(), relay.hash(relay.tip())));
  EXPECT_EQ(relay.reads, 16);
  EXPECT_EQ(run.span(), std::make_pair(uint64_t{5}, uint64_t{20}));
  for (uint64_t h = 5; h <= 20; ++h) {
    EXPECT_EQ(run.hashAt(h), relay.hash(h));
  }

  relay.grow(25);
  relay.reads = 0;
  ASSERT_TRUE(run.cover(5, relay.tip(), relay.hash(relay.tip())));
  EXPECT_EQ(relay.reads, 5) << "blocks 21 to 25";
  relay.reads = 0;
  ASSERT_TRUE(run.cover(10, relay.tip(), relay.hash(relay.tip())));
  EXPECT_EQ(relay.reads, 0) << "the tip is the run's";
}

TEST(LinkedRunTest, ARewindReplacesWhatIsAboveTheMeetingPoint) {
  Relay relay(20);
  LinkedRun run(relay.fetch());
  ASSERT_TRUE(run.cover(0, relay.tip(), relay.hash(relay.tip())));
  const std::string kept = relay.hash(15);
  const std::string dropped = relay.hash(16);
  relay.rewind(15, 22);
  relay.reads = 0;
  ASSERT_TRUE(run.cover(0, relay.tip(), relay.hash(relay.tip())));
  EXPECT_EQ(relay.reads, 7) << "blocks 16 to 22, joined at 15";
  EXPECT_EQ(run.hashAt(15), kept);
  EXPECT_NE(run.hashAt(16), dropped);
  EXPECT_EQ(run.hashAt(16), relay.hash(16));
  EXPECT_EQ(run.span(), std::make_pair(uint64_t{0}, uint64_t{22}));

  // A tip lower than the run's top: the blocks above it go.
  relay.rewind(18, 18);
  ASSERT_TRUE(run.cover(0, relay.tip(), relay.hash(relay.tip())));
  EXPECT_EQ(run.span(), std::make_pair(uint64_t{0}, uint64_t{18}));
}

TEST(LinkedRunTest, ItReachesDownBelowTheRun) {
  Relay relay(30);
  LinkedRun run(relay.fetch());
  ASSERT_TRUE(run.cover(20, relay.tip(), relay.hash(relay.tip())));
  relay.reads = 0;
  ASSERT_TRUE(run.cover(12, relay.tip(), relay.hash(relay.tip())));
  EXPECT_EQ(relay.reads, 8) << "blocks 12 to 19";
  EXPECT_EQ(run.hashAt(12), relay.hash(12));
  run.dropBelow(25);
  EXPECT_EQ(run.span(), std::make_pair(uint64_t{25}, uint64_t{30}));
  EXPECT_FALSE(run.hashAt(24));
}

TEST(LinkedRunTest, ABlockThatIsNotItsHashIsNeverTaken) {
  Relay relay(10);
  LinkedRun run(relay.fetch());
  ASSERT_TRUE(run.cover(8, relay.tip(), relay.hash(relay.tip())));
  // The relay serves other content under block 5's hash.
  relay.at(5).block.slot = 99;
  EXPECT_FALSE(run.cover(2, relay.tip(), relay.hash(relay.tip())));
  EXPECT_EQ(run.span(), std::make_pair(uint64_t{8}, uint64_t{10})) << "nothing kept from a bad read";
  // A tip hash the relay's blocks don't reach.
  LinkedRun fresh(relay.fetch());
  EXPECT_FALSE(fresh.cover(9, relay.tip(), std::string(32, 'x')));
  EXPECT_FALSE(fresh.span());
  EXPECT_FALSE(fresh.cover(11, relay.tip(), relay.hash(relay.tip()))) << "above the tip";
}

TEST(LinkedRunTest, ABlockServedWithoutOneOfItsRecordsIsNeverTaken) {
  Relay relay(4);
  ledger::Ledger::Record record;
  record.type = 1;
  record.data = "a challenge to the bond";
  relay.grow(10, {record});
  LinkedRun run(relay.fetch());
  ASSERT_TRUE(run.cover(5, relay.tip(), relay.hash(relay.tip())));
  // The header (so the hash and the link) as it was; its record gone.
  LinkedRun fresh(relay.fetch());
  relay.at(5).block.records.clear();
  EXPECT_FALSE(fresh.cover(5, relay.tip(), relay.hash(relay.tip())));
  EXPECT_FALSE(fresh.span()) << "nothing kept from a bad read";
}

} // namespace
