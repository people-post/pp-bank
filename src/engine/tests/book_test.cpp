#include "TestBank.h"

#include "ledger/program/Owner.h"

#include <gtest/gtest.h>

#include <limits>

using namespace pp;
using namespace pp::bank::engine;
using namespace pp::bank::contract;
namespace program = pp::ledger::program;
namespace owned = pp::ledger::program::owned;

namespace {

using namespace pp::bank::engine::test_bank;

class BookTest : public ::testing::Test {
protected:
  Book book = makeBook();
  Person alice = person('\x21');
  Person bob = person('\x22');
  std::vector<Effect> log;

  void SetUp() override {
    open(alice, '\x31');
    open(bob, '\x32');
    deposit(alice, 1, 1000, 10);
  }

  void open(const Person& who, char state) {
    auto effect = book.decideOpen(call(who, OpenFields{std::string(1, '\x01') + who.publicKey, filled(state), ""}), 0);
    ASSERT_TRUE(effect);
    take(effect.value());
  }

  void deposit(const Person& who, uint64_t number, uint64_t amount, int64_t now) {
    auto effect = book.decideDeposit(who.id, number, amount, now);
    ASSERT_TRUE(effect);
    take(effect.value());
  }

  void take(const Effect& effect) {
    book.apply(effect);
    log.push_back(effect);
  }

  OwnedLeaf leafOf(const Person& who, int64_t now) const {
    OwnedLeaf leaf = book.account(who.id)->leaf;
    leaf.bringTo(now / PERIOD_MS);
    return leaf;
  }

  uint64_t available(const Person& who, int64_t now) const {
    return book.balances(who.id, static_cast<uint64_t>(now / PERIOD_MS)).available;
  }

  SignedCall transfer(const Person& from, const Person& to, uint64_t credited, int64_t now, char nonce = '\x61') {
    const auto leaf = leafOf(from, now);
    return call(from, TransferFields{"t" + std::to_string(credited), to.id, credited, filled(nonce),
                                     authorize(from, leaf, credited + 2,
                                               owned::creditPurposeToClaim(to.id.bytes(), credited, filled(nonce)))});
  }

  ResultOrError<EntryEffect, Refused> decide(const SignedCall& c, int64_t now) { return book.decideEntry(c, now); }

  uint64_t run(const SignedCall& c, int64_t now) {
    auto effect = decide(c, now);
    EXPECT_TRUE(effect) << (effect ? "" : effect.error().message);
    if (!effect) {
      return 0;
    }
    take(effect.value());
    return effect->entry.seq;
  }

  Refusal refusal(const SignedCall& c, int64_t now) {
    auto effect = decide(c, now);
    EXPECT_TRUE(effect.isError());
    return effect.isError() ? effect.error().code : Refusal::Busy;
  }
};

} // namespace

TEST_F(BookTest, TransferMovesMoneyAndTheFee) {
  const auto seq = run(transfer(alice, bob, 100, 20), 20);
  EXPECT_EQ(available(alice, 20), 898u);
  EXPECT_EQ(available(bob, 20), 100u);
  EXPECT_EQ(book.bankLeaf().amount(), 2u);
  EXPECT_EQ(book.headSeq(), seq);
  EXPECT_EQ(book.entriesOf(alice.id), (std::vector<uint64_t>{1, 2}));
  EXPECT_EQ(book.entriesOf(bob.id), (std::vector<uint64_t>{2}));
  const auto& leaf = book.account(alice.id)->leaf;
  EXPECT_EQ(leaf.debited(), 102u);
  EXPECT_EQ(leaf.credits().size(), 1u);
  EXPECT_EQ(book.account(bob.id)->leaf.credits().front().second, 100u);
  ASSERT_TRUE(book.movement(seq));
  EXPECT_EQ(book.movement(seq)->credited, 100u);
}

TEST_F(BookTest, AuthorizationsAreChecked) {
  const auto signed1 = transfer(alice, bob, 100, 20);
  run(signed1, 20);
  // Signed over the leaf before: stale, with what to sign over.
  auto again = decide(signed1, 20);
  ASSERT_TRUE(again.isError());
  EXPECT_EQ(again.error().code, Refusal::StaleDebit);
  EXPECT_EQ(again.error().debited, 102u);
  EXPECT_EQ(again.error().amount, 898u);
  EXPECT_EQ(again.error().lastAuth, book.account(alice.id)->leaf.lastAuth());

  auto other = transfer(alice, bob, 100, 20, '\x62');
  std::get<TransferFields>(other.fields).credited = 99;
  EXPECT_EQ(refusal(other, 20), Refusal::BadAuthorization);
  auto byBob = transfer(alice, bob, 100, 20);
  std::get<TransferFields>(byBob.fields).authorization =
      authorize(bob, leafOf(alice, 20), 102, owned::creditPurposeToClaim(bob.id.bytes(), 100, filled('\x61')));
  EXPECT_EQ(refusal(byBob, 20), Refusal::BadAuthorization);
  EXPECT_EQ(refusal(transfer(alice, bob, 2000, 20), 20), Refusal::Insufficient);
  EXPECT_EQ(refusal(transfer(alice, alice, 10, 20), 20), Refusal::InvalidRequest);
  EXPECT_EQ(refusal(transfer(alice, person('\x23'), 10, 20), 20), Refusal::UnknownPayee);
  // The cap counts only deposits (BA019): a payment in takes Bob past it.
  deposit(bob, 2, 4890, 20);
  run(transfer(alice, bob, 200, 20), 20);
  EXPECT_EQ(available(bob, 20), 5190u) << "100 paid before, 4890 deposited, 200 paid";
  EXPECT_FALSE(book.decideDeposit(bob.id, 3, 1, 20)) << "a deposit past the cap is not credited";
}

TEST_F(BookTest, ALeafTakesANewKeyEachPeriod) {
  const auto before = book.account(alice.id)->leaf.key();
  const auto signedEarly = transfer(alice, bob, 10, 20);
  const int64_t later = PERIOD_MS + 20;
  EXPECT_NE(leafOf(alice, later).key(), before);
  EXPECT_EQ(refusal(signedEarly, later), Refusal::StaleDebit);
  run(transfer(alice, bob, 10, later), later);
  EXPECT_EQ(available(alice, later), 988u);
  const auto& leaf = book.account(alice.id)->leaf;
  EXPECT_EQ(leaf.period(), 1u);
  EXPECT_EQ(leaf.creditedBefore(), 1000u);
  EXPECT_EQ(leaf.debited(), 12u);
  EXPECT_TRUE(leaf.credits().empty());
}

TEST_F(BookTest, IdempotencyKeys) {
  const auto t = transfer(alice, bob, 100, 20);
  const auto seq = run(t, 20);
  auto same = book.repeatOf(alice.id, "t100", Book::callHash(t));
  ASSERT_TRUE(same && *same);
  EXPECT_EQ(same->value(), seq);
  auto other = book.repeatOf(alice.id, "t100", Book::callHash(transfer(alice, bob, 100, 20, '\x62')));
  ASSERT_TRUE(other && other->isError());
  EXPECT_EQ(other->error().code, Refusal::KeyReused);
  EXPECT_FALSE(book.repeatOf(alice.id, "t101", Book::callHash(t)));
}

TEST_F(BookTest, OpenAgainAndStates) {
  const auto again =
      book.decideOpen(call(alice, OpenFields{std::string(1, '\x01') + alice.publicKey, filled('\x31'), ""}), 0);
  ASSERT_TRUE(again);
  EXPECT_EQ(again->period, 0u);
  auto other =
      book.decideOpen(call(alice, OpenFields{std::string(1, '\x01') + alice.publicKey, filled('\x39'), ""}), 0);
  ASSERT_TRUE(other.isError());
  EXPECT_EQ(other.error().code, Refusal::KeyReused);
  const auto carol = person('\x23');
  // Bob's state stepped on a period: the same keys as Bob's leaf from then.
  auto reused = book.decideOpen(
      call(carol, OpenFields{std::string(1, '\x01') + carol.publicKey, owned::nextState(filled('\x32')), ""}), 1);
  EXPECT_TRUE(reused) << "another account's state gives another key";
}

TEST_F(BookTest, HoldCaptureAndRelease) {
  const int64_t now = 20;
  const auto payerLeaf = leafOf(alice, now);
  const uint64_t expiry = 150; // period 1; its release is for period 2
  HoldTerms terms{alice.id, bob.id, expiry, filled('\x41'), {}, 0};
  owned::Ids ids;
  ids.kind = program::Leaf::KIND_HOLD;
  ids.accountId = bob.id.bytes();
  ids.payerId = alice.id.bytes();
  ids.expirySlot = expiry;
  // The release signed ahead: the hold's leaf in period 2, all 50, to Alice less the release fee.
  OwnedLeaf ahead(ids, filled('\x41'), 0);
  ahead.bringTo(2);
  program::Authorization release;
  release.series = SERIES;
  release.domain = std::string(STATEMENT_DOMAIN);
  release.key = ahead.key();
  release.decrease = 50;
  release.purpose = owned::creditPurposeToClaim(alice.id.bytes(), 49, filled('\x43'));
  ASSERT_TRUE(release.sign(alice.secretKey));
  const auto holdCall = [&](char state, std::string releaseBytes) {
    return call(
        alice,
        HoldFields{std::string("h") + state, bob.id, expiry, 50, filled('\x42'), filled(state), "order",
                   authorize(alice, leafOf(alice, now), 51,
                             owned::creditPurposeToHold(alice.id.bytes(), bob.id.bytes(), expiry, 50, filled('\x42'))),
                   filled('\x43'), std::move(releaseBytes)});
  };
  (void)payerLeaf;
  const auto first = run(holdCall('\x41', release.encode()), now);
  EXPECT_EQ(available(alice, now), 949u);
  EXPECT_EQ(book.balances(alice.id, 0).held, 50u);
  ASSERT_TRUE(book.hold(first));
  EXPECT_EQ(book.entriesOf(bob.id), (std::vector<uint64_t>{first}));
  EXPECT_EQ(book.holdsWithReleaseAhead(), (std::vector<uint64_t>{first}));

  // Alice may not release it before its expiry; Bob captures 20.
  const auto holdLeaf = [&](uint64_t seq, int64_t at) {
    OwnedLeaf leaf = book.hold(seq)->leaf;
    leaf.bringTo(static_cast<uint64_t>(at / PERIOD_MS));
    return leaf;
  };
  auto early = call(alice, ReleaseFields{"r", first, 49, filled('\x44'),
                                         authorize(alice, holdLeaf(first, now), 50,
                                                   owned::creditPurposeToClaim(alice.id.bytes(), 49, filled('\x44')))});
  EXPECT_EQ(refusal(early, now), Refusal::BadAuthorization);
  run(call(bob, CaptureFields{"c", first, 20, filled('\x45'),
                              authorize(bob, holdLeaf(first, now), 21,
                                        owned::creditPurposeToClaim(bob.id.bytes(), 20, filled('\x45')))}),
      now);
  EXPECT_EQ(available(bob, now), 20u);
  EXPECT_TRUE(book.holdsWithReleaseAhead().empty()) << "a capture ends the release signed ahead";

  // A second hold, untouched: its release signed ahead applies in period 2, not before and not after.
  const auto second = run(holdCall('\x46',
                                   [&] {
                                     OwnedLeaf leaf(ids, filled('\x46'), 0);
                                     leaf.bringTo(2);
                                     program::Authorization r = release;
                                     r.key = leaf.key();
                                     r.signature.clear();
                                     EXPECT_TRUE(r.sign(alice.secretKey));
                                     return r.encode();
                                   }()),
                          now);
  EXPECT_FALSE(book.dueRelease(second, PERIOD_MS + 5));
  EXPECT_FALSE(book.dueRelease(second, 3 * PERIOD_MS + 5));
  auto due = book.dueRelease(second, 2 * PERIOD_MS + 5);
  ASSERT_TRUE(due);
  const auto before = available(alice, 2 * PERIOD_MS + 5);
  take(*due);
  EXPECT_EQ(available(alice, 2 * PERIOD_MS + 5), before + 49);
  EXPECT_EQ(book.hold(second)->leaf.amount(), 0u);
  EXPECT_FALSE(book.dueRelease(second, 2 * PERIOD_MS + 6));

  // After the expiry, Alice releases what is left of the first herself: 29 after the capture's 20 and its fee.
  const int64_t late = 2 * PERIOD_MS + 10;
  EXPECT_EQ(holdLeaf(first, late).amount(), 29u);
  run(call(alice, ReleaseFields{"r2", first, 28, filled('\x47'),
                                authorize(alice, holdLeaf(first, late), 29,
                                          owned::creditPurposeToClaim(alice.id.bytes(), 28, filled('\x47')))}),
      late);
  auto gone = call(bob, CaptureFields{"c2", first, 1, filled('\x48'), "x"});
  EXPECT_EQ(refusal(gone, late), Refusal::HoldGone);
}

TEST_F(BookTest, AHoldLivesNoLongerThanTheBankStates) {
  // The payer sets the end, the bank's clock judges it (pp-specs outside-time, rule 2b): at most `hold_max_slots`
  // past the slot the clock is in when the hold is placed. The test book: 30 days of 1 s slots.
  ASSERT_EQ(book.holdMaxSlots(), 30u * 86'400);
  const auto holdAt = [&](int64_t now, uint64_t expiry, char state) {
    return call(
        alice,
        HoldFields{std::string("h") + state, bob.id, expiry, 50, filled('\x42'), filled(state), "order",
                   authorize(alice, leafOf(alice, now), 51,
                             owned::creditPurposeToHold(alice.id.bytes(), bob.id.bytes(), expiry, 50, filled('\x42'))),
                   filled('\x43'), ""});
  };
  const auto refusedFor = [&](const SignedCall& c, int64_t now) {
    auto effect = decide(c, now);
    EXPECT_TRUE(effect.isError());
    return effect.isError() ? effect.error().message : std::string();
  };
  const int64_t now = 20; // slot 0
  const uint64_t most = book.holdMaxSlots();
  EXPECT_NE(refusedFor(holdAt(now, most + 1, '\x41'), now).find("past the longest hold"), std::string::npos);
  EXPECT_NE(refusedFor(holdAt(now, std::numeric_limits<uint64_t>::max(), '\x41'), now).find("past the longest hold"),
            std::string::npos);
  run(holdAt(now, most, '\x41'), now);

  // The bound moves with the clock, not with anything the payer says: 10 periods on, 1000 slots further.
  const int64_t later = 10 * PERIOD_MS + 20; // slot 1000
  EXPECT_NE(refusedFor(holdAt(later, 1000 + most + 1, '\x44'), later).find("past the longest hold"), std::string::npos);
  run(holdAt(later, 1000 + most, '\x44'), later);
}

TEST_F(BookTest, AReleaseSignedAheadIsNeverWrittenPastTheClosingPeriod) {
  const int64_t now = 20;
  const uint64_t expiry = 150; // period 1; its release is for period 2
  owned::Ids ids;
  ids.kind = program::Leaf::KIND_HOLD;
  ids.accountId = bob.id.bytes();
  ids.payerId = alice.id.bytes();
  ids.expirySlot = expiry;
  OwnedLeaf ahead(ids, filled('\x41'), 0);
  ahead.bringTo(2);
  program::Authorization release;
  release.series = SERIES;
  release.domain = std::string(STATEMENT_DOMAIN);
  release.key = ahead.key();
  release.decrease = 50;
  release.purpose = owned::creditPurposeToClaim(alice.id.bytes(), 49, filled('\x43'));
  ASSERT_TRUE(release.sign(alice.secretKey));
  const auto seq = run(call(alice, HoldFields{"h", bob.id, expiry, 50, filled('\x42'), filled('\x41'), "order",
                                              authorize(alice, leafOf(alice, now), 51,
                                                        owned::creditPurposeToHold(alice.id.bytes(), bob.id.bytes(),
                                                                                   expiry, 50, filled('\x42'))),
                                              filled('\x43'), release.encode()}),
                       now);
  ASSERT_TRUE(book.dueRelease(seq, 2 * PERIOD_MS + 5)) << "due in period 2 while the bank is open";

  // Closing with period 1: period 2 is past the final commitment, so the release is dead and the hold's leaf goes
  // into the final tree as it stands.
  take(ClosingEffect{1}); // as `setup close` journals it
  EXPECT_FALSE(book.dueRelease(seq, 2 * PERIOD_MS + 5));
}

TEST_F(BookTest, RefundMoveAndWithdraw) {
  const auto paid = run(transfer(alice, bob, 100, 20), 20);
  const auto refund = [&](uint64_t credited, char nonce) {
    return call(bob, RefundFields{"rf" + std::to_string(credited), paid, credited, filled(nonce),
                                  authorize(bob, leafOf(bob, 20), credited + 1,
                                            owned::creditPurposeToClaim(alice.id.bytes(), credited, filled(nonce)))});
  };
  run(refund(60, '\x71'), 20);
  EXPECT_EQ(available(alice, 20), 958u);
  EXPECT_EQ(book.movement(paid)->refunded, 60u);
  EXPECT_EQ(refusal(refund(41, '\x72'), 20), Refusal::InvalidRequest);

  // Alice moves her whole leaf to a fresh state.
  const auto oldKey = book.account(alice.id)->leaf.key();
  const auto leaf = leafOf(alice, 20);
  run(call(alice,
           MoveFields{"mv", filled('\x3a'), leaf.amount() - 1, filled('\x73'),
                      authorize(alice, leaf, leaf.amount(),
                                owned::creditPurposeToClaim(alice.id.bytes(), leaf.amount() - 1, filled('\x73')))}),
      20);
  EXPECT_NE(book.account(alice.id)->leaf.key(), oldKey);
  EXPECT_EQ(available(alice, 20), 957u);
  EXPECT_EQ(book.account(alice.id)->leaf.debited(), 0u);

  run(call(alice,
           WithdrawFields{"w", 500, 1234,
                          authorize(alice, leafOf(alice, 20), 503, program::owned::payoutPurpose(VAULT, 500, 1234))}),
      20);
  EXPECT_EQ(available(alice, 20), 454u);
  ASSERT_EQ(book.owedPayouts().size(), 1u);
  const OwedPayout owed = book.owedPayouts().front();
  EXPECT_EQ(owed.destination, 1234u);
  EXPECT_EQ(owed.amount, 500u);
  // What the vault's withdraw proves it by: the authorization as signed, and what rebuilds the leaf it lowers.
  auto auth = program::Authorization::decode(owed.authorization);
  ASSERT_TRUE(auth);
  EXPECT_EQ(auth->purpose, program::owned::payoutPurpose(VAULT, 500, 1234));
  EXPECT_TRUE(auth->verify(alice.publicKey));
  const OwnedLeaf& now = book.account(alice.id)->leaf;
  EXPECT_EQ(auth->key, now.key());
  EXPECT_EQ(owed.publicKey, alice.publicKey);
  EXPECT_EQ(owed.salt, now.salt());
  EXPECT_EQ(owed.ids.keyFor(owed.salt), auth->key) << "the ids and salt rebuild the key";
  EXPECT_EQ(owed.leafAmount, now.amount());
  EXPECT_EQ(owed.entryHash, book.headHash());

  // Once the vault holds its payout, the book owes it no more.
  EXPECT_FALSE(book.decideWithdrawn(owed.seq + 1, 3));
  auto held = book.decideWithdrawn(owed.seq, 3);
  ASSERT_TRUE(held);
  book.apply(held.value());
  EXPECT_TRUE(book.owedPayouts().empty());
  EXPECT_EQ(book.withdrawn().at(owed.seq), 3u);
  EXPECT_FALSE(book.decideWithdrawn(owed.seq, 3)) << "once";
}

TEST_F(BookTest, AReplayReachesTheSameState) {
  run(transfer(alice, bob, 100, 20), 20);
  run(transfer(bob, alice, 10, PERIOD_MS + 1), PERIOD_MS + 1);
  Book replica = makeBook();
  for (const auto& effect : log) {
    replica.apply(effect);
  }
  EXPECT_EQ(replica.headSeq(), book.headSeq());
  EXPECT_EQ(replica.headHash(), book.headHash());
  EXPECT_EQ(replica.account(alice.id)->leaf, book.account(alice.id)->leaf);
  EXPECT_EQ(replica.account(bob.id)->leaf, book.account(bob.id)->leaf);
  EXPECT_EQ(replica.bankLeaf(), book.bankLeaf());
}
