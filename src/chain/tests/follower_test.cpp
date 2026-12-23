// The follower (projects/ledger DESIGN § 1): final blocks only, in order; a broken link at its position is a final
// block rewound, a stop; the challenges the bank's bond opened, picked out.

#include "TestChain.h"

#include "bank/chain/Follower.h"

#include "ledger/program/Bond.h"

#include <gtest/gtest.h>

using namespace pp::bank::chain;
using namespace pp::bank::chain::test_chain;
namespace bond = pp::ledger::program::bond;

namespace {

constexpr uint64_t BOND = 41;

class FollowerTest : public ::testing::Test {
protected:
  TestChain chain{10};
  ScriptedView view{chain};
  Follower follower{view, BOND};

  void SetUp() override {
    view.state.tip = 10;
    view.state.finalized = 10;
  }
  Position at(uint64_t h) const { return Position{h, chain.at(h).hash}; }
};

TEST_F(FollowerTest, ItReadsFinalBlocksInOrder) {
  chain.grow(15);
  view.state.tip = 15;
  view.state.finalized = 13;
  auto step = follower.step(at(10), 100);
  ASSERT_TRUE(step) << step.error().message;
  EXPECT_TRUE(step.value().stop.empty());
  EXPECT_EQ(step.value().to, at(13)) << "none above the finalized height";

  auto paged = follower.step(at(10), 2);
  ASSERT_TRUE(paged);
  EXPECT_EQ(paged.value().to, at(12));

  auto none = follower.step(at(13), 100);
  ASSERT_TRUE(none);
  EXPECT_EQ(none.value().to, at(13));
}

TEST_F(FollowerTest, ItPicksOutTheChallengesTheBondOpened) {
  chain.grow(11, {programCall(7, BOND, bond::M_CHALLENGE, {500}), programCall(7, BOND + 1, bond::M_CHALLENGE, {501}),
                  programCall(7, BOND, bond::M_SLASH, {502})});
  chain.grow(12, {programCall(8, BOND, bond::M_CHALLENGE, {503}, pp::ledger::Ledger::TxProgramCall::OUTCOME_NONE)});
  chain.grow(13, {programCall(9, BOND, bond::M_CHALLENGE, {504, 7, 505}, pp::ledger::Ledger::TxProgramCall::OUTCOME_OK,
                              std::vector<uint64_t>{504})});
  view.state.tip = view.state.finalized = 13;
  auto step = follower.step(at(10), 100);
  ASSERT_TRUE(step);
  EXPECT_EQ(step.value().challenges, (std::vector<uint64_t>{500, 504}))
      << "another account's challenge, another method, a call not run, ids named and not made: none of the bond's";
  EXPECT_EQ(step.value().to, at(13));
}

TEST_F(FollowerTest, AFinalBlockRewoundStopsIt) {
  const Position held = at(10);
  chain.rewind(8, 14);
  view.state.tip = view.state.finalized = 14;
  auto step = follower.step(held, 100);
  ASSERT_TRUE(step);
  EXPECT_NE(step.value().stop.find("final blocks were rewound"), std::string::npos) << step.value().stop;
  EXPECT_EQ(step.value().to, held) << "nothing read across a stop";

  view.state.tip = 7;
  view.state.finalized = 7;
  auto below = follower.step(held, 100);
  ASSERT_TRUE(below);
  EXPECT_NE(below.value().stop.find("below block 10"), std::string::npos) << below.value().stop;
}

TEST_F(FollowerTest, TheChainsStopIsItsStop) {
  chain.grow(12);
  view.state.tip = view.state.finalized = 12;
  view.state.stop = "a takeover under way";
  auto step = follower.step(at(10), 100);
  ASSERT_TRUE(step);
  EXPECT_EQ(step.value().stop, "a takeover under way");
  EXPECT_EQ(step.value().to, at(10));
}

} // namespace
