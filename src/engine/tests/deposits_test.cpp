// Final deposits accounted for (projects/ledger DESIGN § 2): credited by their reference up to the cap, the rest to
// return; none of the bank's, all returned; in order, journaled with the deposit's record.

#include "TestBank.h"

#include "bank/engine/Effects.h"
#include "bank/engine/Journal.h"

#include "ledger/program/Owner.h"

#include <gtest/gtest.h>

using namespace pp;
using namespace pp::bank::engine;
using namespace pp::bank::engine::test_bank;
using pp::bank::contract::OpenFields;

namespace {

class DepositsSeenTest : public ::testing::Test {
protected:
  Book book = makeBook();
  Person alice = person('\x21');
  std::vector<Effect> log;

  void SetUp() override {
    auto opened =
        book.decideOpen(call(alice, OpenFields{std::string(1, '\x01') + alice.publicKey, filled('\x31'), ""}), 0);
    ASSERT_TRUE(opened);
    take(opened.value());
  }
  void take(const Effect& effect) {
    book.apply(effect);
    log.push_back(effect);
  }
  std::string referenceFor(char nonce) {
    auto choice = book.decideRef(alice.id, filled(nonce));
    if (choice.keep) {
      take(*choice.keep);
    }
    return choice.reference;
  }
  SeenDeposit seen(uint64_t number, uint64_t amount, std::string reference) {
    return SeenDeposit{number, 900, 40 + number, std::move(reference), amount};
  }
  uint64_t aliceHas() const { return book.balances(alice.id, 0).available; }
};

TEST_F(DepositsSeenTest, ADepositUnderItsReferenceIsCredited) {
  const std::string ref = referenceFor('\x61');
  auto d = book.decideSeen(seen(0, 700, ref), 10);
  ASSERT_TRUE(d) << d.error().message;
  EXPECT_EQ(d.value().account, alice.id);
  EXPECT_EQ(d.value().credited, 700u);
  EXPECT_EQ(d.value().returned(), 0u);
  ASSERT_TRUE(d.value().credit);
  EXPECT_EQ(d.value().credit->legs.front().creditId, program::owned::depositCreditId(VAULT, 0));
  take(d.value());
  EXPECT_EQ(aliceHas(), 700u);
  EXPECT_TRUE(book.depositRef(ref)->used) << "no longer open";
  EXPECT_EQ(book.depositsFrom(), 1u);
  ASSERT_NE(book.deposit(0), nullptr);

  // A second deposit under the same reference is credited like the first (a reference stays its account's).
  auto again = book.decideSeen(seen(1, 300, ref), 10);
  ASSERT_TRUE(again);
  EXPECT_EQ(again.value().credited, 300u);
}

TEST_F(DepositsSeenTest, PastTheCapTheRestIsReturned) {
  const std::string ref = referenceFor('\x61');
  auto over = book.decideSeen(seen(0, 6000, ref), 10);
  ASSERT_TRUE(over);
  EXPECT_EQ(over.value().credited, 5000u) << "up to the cap";
  EXPECT_EQ(over.value().returned(), 1000u);
  take(over.value());
  auto past = book.decideSeen(seen(1, 50, ref), 10);
  ASSERT_TRUE(past);
  EXPECT_EQ(past.value().account, alice.id);
  EXPECT_EQ(past.value().credited, 0u) << "into an account at the cap, all returned";
  EXPECT_FALSE(past.value().credit);
}

TEST_F(DepositsSeenTest, ADepositUnderNoReferenceOfTheBanksIsReturnedWhole) {
  auto stranger = book.decideSeen(seen(0, 400, std::string(32, 'z')), 10);
  ASSERT_TRUE(stranger);
  EXPECT_FALSE(stranger.value().account);
  EXPECT_EQ(stranger.value().returned(), 400u);
  take(stranger.value());
  EXPECT_EQ(book.depositsFrom(), 1u);
}

TEST_F(DepositsSeenTest, DepositsAreTakenInOrderOnce) {
  const std::string ref = referenceFor('\x61');
  EXPECT_FALSE(book.decideSeen(seen(1, 100, ref), 10)) << "0 is next";
  take(book.decideSeen(seen(0, 100, ref), 10).value());
  EXPECT_FALSE(book.decideSeen(seen(0, 100, ref), 10)) << "once";
  EXPECT_FALSE(book.decideSeen(seen(1, 0, ref), 10));
  EXPECT_FALSE(book.decideSeen(seen(1, 100, "short"), 10));
}

TEST_F(DepositsSeenTest, TheyAreJournaledAndReplayed) {
  const std::string ref = referenceFor('\x61');
  take(book.decideSeen(seen(0, 6000, ref), 10).value());
  take(book.decideSeen(seen(1, 70, std::string(32, 'z')), 10).value());

  auto journal = Journal::open(":memory:");
  ASSERT_TRUE(journal);
  for (const Effect& effect : log) {
    auto decoded = decodeEffect(encodeEffect(effect));
    ASSERT_TRUE(decoded) << decoded.error().message;
    EXPECT_EQ(decoded.value(), effect);
    ASSERT_TRUE(journal.value()->append(effect));
  }
  const auto& credit = *std::get<DepositEffect>(log[2]).credit;
  auto indexed = journal.value()->entry(credit.entry.seq);
  ASSERT_TRUE(indexed);
  ASSERT_TRUE(indexed.value()) << "a deposit's credit is an entry the statements read";
  EXPECT_EQ(*indexed.value(), credit);

  Book replayed = makeBook();
  ASSERT_TRUE(journal.value()->replay(replayed));
  EXPECT_EQ(replayed.depositsFrom(), 2u);
  EXPECT_EQ(*replayed.deposit(0), std::get<DepositEffect>(log[2]));
  EXPECT_EQ(replayed.balances(alice.id, 0).available, 5000u);
  EXPECT_TRUE(replayed.depositRef(ref)->used);
}

TEST_F(DepositsSeenTest, ADepositEffectThatDoesNotAddUpIsRefused) {
  const std::string ref = referenceFor('\x61');
  DepositEffect d = book.decideSeen(seen(0, 700, ref), 10).value();
  DepositEffect more = d;
  more.credited = 800;
  EXPECT_FALSE(decodeEffect(encodeEffect(more)));
  DepositEffect noEntry = d;
  noEntry.credit.reset();
  EXPECT_FALSE(decodeEffect(encodeEffect(noEntry)));
  DepositEffect noAccount = d;
  noAccount.account.reset();
  EXPECT_FALSE(decodeEffect(encodeEffect(noAccount)));
}

} // namespace
