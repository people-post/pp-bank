// Deposit references (CALLS `deposit_ref`): kept before they are answered, so a deposit is always credited by one.

#include "TestBank.h"

#include "bank/engine/Effects.h"
#include "bank/engine/Journal.h"

#include "ledger/program/Owner.h"

#include <gtest/gtest.h>

using namespace pp;
using namespace pp::bank::engine;
using namespace pp::bank::engine::test_bank;

namespace {

TEST(RefsTest, TheSameNonceGivesTheSameReference) {
  Book book = makeBook();
  const Person alice = person('\x21');
  auto first = book.decideRef(alice.id, filled('\x61'));
  ASSERT_TRUE(first.keep);
  EXPECT_EQ(first.reference, program::owned::depositReference(alice.id.bytes(), filled('\x61')));
  EXPECT_EQ(first.nonce, filled('\x61'));
  book.apply(*first.keep);
  ASSERT_NE(book.depositRef(first.reference), nullptr);
  EXPECT_EQ(book.depositRef(first.reference)->account, alice.id);

  auto again = book.decideRef(alice.id, filled('\x61'));
  EXPECT_FALSE(again.keep) << "nothing written";
  EXPECT_EQ(again.reference, first.reference);
  EXPECT_EQ(again.nonce, first.nonce);
}

TEST(RefsTest, AtTheCapTheOldestOpenReferenceComesBack) {
  Book book = makeBook();
  const Person alice = person('\x21');
  const Person bob = person('\x22');
  std::vector<std::string> kept;
  for (char n = '\x61'; n < '\x61' + static_cast<char>(book.config().openRefs); ++n) {
    auto choice = book.decideRef(alice.id, filled(n));
    ASSERT_TRUE(choice.keep);
    book.apply(*choice.keep);
    kept.push_back(choice.reference);
  }
  auto over = book.decideRef(alice.id, filled('\x70'));
  EXPECT_FALSE(over.keep) << "the new nonce is dropped";
  EXPECT_EQ(over.reference, kept.front());
  EXPECT_EQ(over.nonce, filled('\x61')) << "with its own nonce, which the client keeps";
  // A nonce already handed out still answers its own reference.
  EXPECT_EQ(book.decideRef(alice.id, filled('\x63')).reference, kept[2]);
  // Another account's count is its own.
  EXPECT_TRUE(book.decideRef(bob.id, filled('\x70')).keep);
}

TEST(RefsTest, ReferencesAreJournaledAndReplayed) {
  Book book = makeBook();
  const Person alice = person('\x21');
  auto choice = book.decideRef(alice.id, filled('\x61'));
  ASSERT_TRUE(choice.keep);
  const Effect effect(*choice.keep);
  auto decoded = decodeEffect(encodeEffect(effect));
  ASSERT_TRUE(decoded) << decoded.error().message;
  EXPECT_EQ(decoded.value(), effect);

  auto journal = Journal::open(":memory:");
  ASSERT_TRUE(journal);
  ASSERT_TRUE(journal.value()->append(effect));
  Book replayed = makeBook();
  ASSERT_TRUE(journal.value()->replay(replayed));
  ASSERT_NE(replayed.depositRef(choice.reference), nullptr);
  EXPECT_EQ(replayed.depositRef(choice.reference)->nonce, filled('\x61'));
  EXPECT_FALSE(replayed.decideRef(alice.id, filled('\x61')).keep);
}

TEST(RefsTest, AReferenceEffectThatIsNotTheAccountsIsRefused) {
  const Person alice = person('\x21');
  const Person bob = person('\x22');
  RefEffect forged{alice.id, filled('\x61'), program::owned::depositReference(bob.id.bytes(), filled('\x61'))};
  EXPECT_FALSE(decodeEffect(encodeEffect(forged)));
  RefEffect shortNonce{alice.id, "n", program::owned::depositReference(alice.id.bytes(), "n")};
  EXPECT_FALSE(decodeEffect(encodeEffect(shortNonce)));
}

} // namespace
