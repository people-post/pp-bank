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
  EXPECT_FALSE(book.decideSeen(seen(1, 100, "short"), 10));
}

TEST_F(DepositsSeenTest, ADepositWithNothingLeftIsSeenAndTheNextRead) {
  // Refunded by anyone after the vault's close, before the bank first read it: nothing to account for, and it must
  // not hold back the deposits after it.
  const std::string ref = referenceFor('\x61');
  auto empty = book.decideSeen(seen(0, 0, ref), 10);
  ASSERT_TRUE(empty) << empty.error().message;
  EXPECT_FALSE(empty.value().account);
  EXPECT_EQ(empty.value().credited, 0u);
  EXPECT_EQ(empty.value().returned(), 0u);
  auto replayed = decodeEffect(encodeEffect(empty.value()));
  ASSERT_TRUE(replayed) << "journaled and replayed";
  take(replayed.value());
  EXPECT_EQ(book.depositsFrom(), 1u);
  EXPECT_TRUE(book.returnsOwed().empty());
  EXPECT_FALSE(book.depositRef(ref)->used) << "still open: nothing came in under it";
  auto next = book.decideSeen(seen(1, 300, ref), 10);
  ASSERT_TRUE(next);
  EXPECT_EQ(next.value().credited, 300u);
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

namespace {

// Periods are 100 s: period 0 is [0, 100 s), period 1 [100 s, 200 s).
constexpr int64_t IN_0 = 50'000;
constexpr int64_t IN_1 = 150'000;
constexpr int64_t IN_2 = 250'000;

TEST_F(DepositsSeenTest, AReturnIsOwedUntilItsRecordIsInABlock) {
  const std::string ref = referenceFor('\x61');
  take(book.decideSeen(seen(0, 6000, ref), 10).value());
  take(book.decideSeen(seen(1, 70, std::string(32, 'z')), 10).value());
  take(book.decideSeen(seen(2, 1, std::string(32, 'z')), 10).value());
  EXPECT_EQ(book.returnsOwed(), (std::vector<OwedReturn>{{0, 5000}, {1, 0}, {2, 0}})) << "down to what it credited";

  // A record pending isn't a return made; a dead one leaves it owed; one in a block settles it.
  auto sent = book.decideRecord(RecordKind::Return, objectOf(1), "bytes", 1'000);
  ASSERT_TRUE(sent);
  take(sent.value());
  EXPECT_EQ(book.returnsOwed().size(), 3u);
  take(book.decideSettled(sent.value().id, SettledEffect::Outcome::Dead, 0).value());
  EXPECT_EQ(book.returnsOwed().size(), 3u);
  auto again = book.decideRecord(RecordKind::Return, objectOf(1), "bytes2", 2'000);
  ASSERT_TRUE(again) << "a dead one is built again";
  take(again.value());
  take(book.decideSettled(again.value().id, SettledEffect::Outcome::Included, 77).value());
  EXPECT_EQ(book.returnsOwed(), (std::vector<OwedReturn>{{0, 5000}, {2, 0}}));
  EXPECT_EQ(book.includedAt(again.value().id), std::optional<uint64_t>(77));

  Book replayed = makeBook();
  for (const Effect& effect : log) {
    replayed.apply(decodeEffect(encodeEffect(effect)).value());
  }
  EXPECT_EQ(replayed.returnsOwed(), book.returnsOwed()) << "kept by the journal";
}

TEST(CloseGateTest, WithoutTheChainPeriodsFollowTheClock) {
  Book book = makeBook();
  EXPECT_EQ(book.bookPeriod(IN_1), std::optional<uint64_t>(1));
  EXPECT_FALSE(book.overdue(IN_2));
  EXPECT_FALSE(book.decideClose(0, 500, IN_1));
}

TEST(CloseGateTest, APeriodClosesOnceItsDueDepositsAreIn) {
  Book book = makeBook(SERIES, true);
  const Person alice = person('\x21');
  book.apply(book.decideOpen(call(alice, OpenFields{std::string(1, '\x01') + alice.publicKey, filled('\x31'), ""}), 0)
                 .value());
  EXPECT_EQ(book.bookPeriod(IN_0), std::optional<uint64_t>(0));
  EXPECT_FALSE(book.overdue(IN_0));
  EXPECT_FALSE(book.decideClose(0, 50, IN_0)) << "period 0 has not ended";

  // The clock is in period 1; the book stays in 0 and entries wait.
  EXPECT_EQ(book.bookPeriod(IN_1), std::optional<uint64_t>(0));
  EXPECT_TRUE(book.overdue(IN_1));
  auto waits =
      book.decideEntry(call(alice, pp::bank::contract::TransferFields{"t", alice.id, 1, filled('\x61'), ""}), IN_1);
  ASSERT_FALSE(waits);
  EXPECT_EQ(waits.error().code, pp::bank::contract::Refusal::Busy);
  EXPECT_EQ(waits.error().retryAfterS, 1u);

  // The vault counts deposit 0 due (the rule is the vault's; here only its count).
  auto early = book.decideClose(1, 120, IN_1);
  ASSERT_FALSE(early);
  EXPECT_NE(early.error().message.find("deposits 0 to 0 are due"), std::string::npos);
  auto ref = book.decideRef(alice.id, filled('\x61'));
  book.apply(*ref.keep);
  book.apply(book.decideSeen(SeenDeposit{0, 900, 10, ref.reference, 400}, IN_1).value());
  book.apply(book.decideSeen(SeenDeposit{1, 900, 95, ref.reference, 100}, IN_1).value());
  auto close = book.decideClose(1, 120, IN_1);
  ASSERT_TRUE(close) << close.error().message;
  EXPECT_EQ(close.value(), (CloseEffect{0, 2})) << "counts every deposit accounted for, at least the due";
  EXPECT_EQ(book.balances(alice.id, 0).available, 500u) << "credited in period 0";
  book.apply(close.value());
  EXPECT_EQ(book.firstOpen(), 1u);
  EXPECT_EQ(book.closedDeposits(0), std::optional<uint64_t>(2));
  EXPECT_EQ(book.bookPeriod(IN_1), std::optional<uint64_t>(1));
  EXPECT_FALSE(book.overdue(IN_1));

  // Period 1 closes only from a vault read at or after its start.
  auto before = book.decideClose(2, 99, IN_2);
  ASSERT_FALSE(before);
  EXPECT_NE(before.error().message.find("read before period 1 started"), std::string::npos);
  EXPECT_TRUE(book.decideClose(2, 100, IN_2));

  const Effect effect(close.value());
  EXPECT_EQ(decodeEffect(encodeEffect(effect)).value(), effect);
}

TEST(CloseGateTest, AClosedPeriodKeepsItsLeavesBroughtToIt) {
  Book book = makeBook(SERIES, true);
  const Person alice = person('\x21');
  book.apply(book.decideOpen(call(alice, OpenFields{std::string(1, '\x01') + alice.publicKey, filled('\x31'), ""}), 0)
                 .value());
  auto ref = book.decideRef(alice.id, filled('\x61'));
  book.apply(*ref.keep);
  book.apply(book.decideSeen(SeenDeposit{0, 900, 10, ref.reference, 400}, IN_0).value());
  EXPECT_EQ(book.closedPeriod(0), nullptr) << "not closed";
  book.apply(book.decideClose(1, 120, IN_1).value());

  const auto zero = book.closedPeriod(0);
  ASSERT_NE(zero, nullptr);
  EXPECT_EQ(zero->period, 0u);
  EXPECT_TRUE(zero->fault.empty());
  ASSERT_EQ(zero->leaves.size(), 2u) << "alice's and the bank's";
  EXPECT_LT(zero->leaves[0].key(), zero->leaves[1].key()) << "by key";
  uint64_t total = 0;
  for (const OwnedLeaf& leaf : zero->leaves) {
    EXPECT_EQ(leaf.period(), 0u);
    EXPECT_FALSE(leaf.contentHash().empty());
    total += leaf.amount();
  }
  EXPECT_EQ(total, 400u);
  // The deposit's credit, one leg: one statement, at `seq · 16`, the last the period covers.
  ASSERT_EQ(zero->statements.size(), 1u);
  EXPECT_EQ(zero->statements[0].sequence, book.headSeq() * 16);
  EXPECT_EQ(zero->lastSequence, book.headSeq() * 16);

  // Period 1 closes with nothing changed in it: the same leaves, brought to it; period 0's stay as they were.
  book.apply(book.decideClose(1, 200, IN_2).value());
  const auto one = book.closedPeriod(1);
  ASSERT_NE(one, nullptr);
  ASSERT_EQ(one->leaves.size(), 2u);
  EXPECT_TRUE(one->statements.empty()) << "a period's own statements only";
  EXPECT_EQ(one->lastSequence, zero->lastSequence) << "it signed none: the one before's";
  for (const OwnedLeaf& leaf : one->leaves) {
    EXPECT_EQ(leaf.period(), 1u);
  }
  EXPECT_EQ(book.closedPeriod(0)->leaves[0].period(), 0u);
}

TEST(CloseGateTest, AnEmptiedLeafStaysWhileTheSeriesKeepsItsLastPeriod) {
  Book book = makeBook(SERIES, true);
  const Person alice = person('\x21');
  book.apply(book.decideOpen(call(alice, OpenFields{std::string(1, '\x01') + alice.publicKey, filled('\x31'), ""}), 0)
                 .value());
  auto ref = book.decideRef(alice.id, filled('\x61'));
  book.apply(*ref.keep);
  book.apply(book.decideSeen(SeenDeposit{0, 900, 10, ref.reference, 400}, IN_0).value());
  // Alice moves her whole leaf to a fresh state in period 0: the old one is lowered to nothing.
  OwnedLeaf leaf = book.account(alice.id)->leaf;
  leaf.bringTo(0);
  const std::string oldKey = leaf.key();
  auto moved = book.decideEntry(
      call(alice, pp::bank::contract::MoveFields{"mv", filled('\x3a'), leaf.amount() - 1, filled('\x73'),
                                                 authorize(alice, leaf, leaf.amount(),
                                                           owned::creditPurposeToClaim(
                                                               alice.id.bytes(), leaf.amount() - 1, filled('\x73')))}),
      IN_0);
  ASSERT_TRUE(moved) << moved.error().message;
  book.apply(moved.value());

  // The series keeps 16 commitments: a challenge of the move's statement may target any of periods 0 to 15.
  const auto chain = owned::chainKeys(leaf.ids(), leaf.state(), 17);
  for (uint64_t p = 0; p <= 16; ++p) {
    auto closed = book.decideClose(1, 100 * p + 20, static_cast<int64_t>(100'000 * p + 150'000));
    ASSERT_TRUE(closed) << p;
    book.apply(closed.value());
    const auto period = book.closedPeriod(p);
    ASSERT_NE(period, nullptr);
    const auto old = std::find_if(period->leaves.begin(), period->leaves.end(),
                                  [&](const OwnedLeaf& l) { return l.key() == chain[p]; });
    if (p < 16) {
      ASSERT_NE(old, period->leaves.end()) << "period " << p;
      EXPECT_EQ(old->amount(), 0u);
      EXPECT_EQ(old->debited(), 400u) << "its running total, which the owner's test reads";
    } else {
      EXPECT_EQ(old, period->leaves.end()) << "past what the series keeps";
    }
  }
  EXPECT_EQ(chain[0], oldKey);
}

/** A closing bank (projects/ledger DESIGN § 2, "Closing, step by step"): no new money, entries until its last period. */
class ClosingTest : public ::testing::Test {
protected:
  Book book = makeBook(SERIES, true);
  Person alice = person('\x21');
  Person bob = person('\x22');

  void SetUp() override {
    for (const Person* who : {&alice, &bob}) {
      auto opened =
          book.decideOpen(call(*who, OpenFields{std::string(1, '\x01') + who->publicKey, filled('\x31'), ""}), 0);
      ASSERT_TRUE(opened);
      book.apply(opened.value());
    }
    auto choice = book.decideRef(alice.id, filled('\x61'));
    book.apply(*choice.keep);
    reference = choice.reference;
    auto credited = book.decideSeen(SeenDeposit{0, 900, 40, reference, 700}, 10);
    ASSERT_TRUE(credited);
    book.apply(credited.value());
  }
  ResultOrError<EntryEffect, Refused> transfer(uint64_t credited, int64_t nowMs, char nonce = '\x62') {
    OwnedLeaf leaf = book.account(alice.id)->leaf;
    leaf.bringTo(book.firstOpen());
    return book.decideEntry(call(alice,
                                 pp::bank::contract::TransferFields{
                                     std::string("t") + nonce, bob.id, credited, filled(nonce),
                                     authorize(alice, leaf, credited + 2,
                                               owned::creditPurposeToClaim(bob.id.bytes(), credited, filled(nonce)))}),
                            nowMs);
  }
  std::string reference;
};

TEST_F(ClosingTest, NoNewMoneyAndNoEntryPastItsLastPeriod) {
  ASSERT_FALSE(makeBook().decideClosing(0, 10)) << "a bank bound to no ledger makes no final commitment";
  auto closing = book.decideClosing(0, 10);
  ASSERT_TRUE(closing) << closing.error().message;
  book.apply(closing.value());
  EXPECT_EQ(book.closing(), std::optional<uint64_t>(0));
  EXPECT_TRUE(book.decideClosing(0, 10)) << "the same again";
  EXPECT_FALSE(book.decideClosing(1, 10)) << "once";

  const Person carol = person('\x23');
  auto open = book.decideOpen(call(carol, OpenFields{std::string(1, '\x01') + carol.publicKey, filled('\x32'), ""}), 0);
  ASSERT_FALSE(open);
  EXPECT_EQ(open.error().code, pp::bank::contract::Refusal::Frozen);
  EXPECT_TRUE(book.decideOpen(call(alice, OpenFields{std::string(1, '\x01') + alice.publicKey, filled('\x31'), ""}), 0))
      << "an account's open again answers as before";

  auto deposit = book.decideSeen(SeenDeposit{1, 900, 41, reference, 300}, 10);
  ASSERT_TRUE(deposit);
  EXPECT_EQ(deposit.value().credited, 0u) << "returned whole";
  book.apply(deposit.value());

  auto inLast = transfer(100, 10);
  ASSERT_TRUE(inLast) << inLast.error().message << ": withdrawals and payments go on in its last period";
  book.apply(inLast.value());

  ASSERT_TRUE(book.decideClose(book.depositsFrom(), 120, 150'000));
  book.apply(book.decideClose(book.depositsFrom(), 120, 150'000).value());
  auto after = transfer(50, 150'000, '\x63');
  ASSERT_FALSE(after);
  EXPECT_EQ(after.error().code, pp::bank::contract::Refusal::Frozen);
}

// The vault refuses a return once the series ended, and the final commitment counts only the deposits its period's
// close took: one past that count goes back by the close's refund, so no return of it is owed.
TEST_F(ClosingTest, ADepositPastTheFinalCountIsTheClosesToRefundNoReturnOwed) {
  book.apply(book.decideClosing(0, 10).value());
  auto counted = book.decideSeen(SeenDeposit{1, 900, 41, reference, 300}, 10);
  ASSERT_TRUE(counted);
  book.apply(counted.value());
  auto closed = book.decideClose(book.depositsFrom(), 120, 150'000);
  ASSERT_TRUE(closed) << closed.error().message;
  book.apply(closed.value());
  ASSERT_EQ(book.closedDeposits(0), std::optional<uint64_t>(2));
  ASSERT_EQ(book.returnsOwed().size(), 1u) << "deposit 1's return: the final commitment counts it";
  EXPECT_EQ(book.returnsOwed()[0].deposit, 1u);

  auto late = book.decideSeen(SeenDeposit{2, 900, 200, reference, 300}, 150'000);
  ASSERT_TRUE(late);
  EXPECT_EQ(late.value().credited, 0u);
  book.apply(late.value());
  ASSERT_EQ(book.returnsOwed().size(), 1u) << "none of deposit 2, past the final count";
  EXPECT_EQ(book.returnsOwed()[0].deposit, 1u);
}

TEST_F(ClosingTest, ItCanEndOnlyWithAPeriodNotYetClosing) {
  book.apply(book.decideClose(book.depositsFrom(), 120, 150'000).value());
  EXPECT_FALSE(book.decideClosing(0, 150'000)) << "period 0 closed";
  EXPECT_TRUE(book.decideClosing(1, 150'000));
  EXPECT_TRUE(book.decideClosing(5, 150'000)) << "a later one the operator names";
}

} // namespace
