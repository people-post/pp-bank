#include "bank/contract/Receipt.h"

#include "crypto/MlDsa.h"

#include <gtest/gtest.h>

using namespace pp::bank::contract;

TEST(Receipt, SequenceIsSeqTimesSixteenPlusIndex) {
  EXPECT_EQ(legSequence(1, 0), 16u);
  EXPECT_EQ(legSequence(3, 15), 63u);
  EXPECT_FALSE(legSequence(3, 16));
  EXPECT_FALSE(legSequence(0, 0));
  EXPECT_FALSE(legSequence(Entry::MAX_SEQ + 1, 0));
  EXPECT_EQ(legSequence(Entry::MAX_SEQ, 15), UINT64_MAX);
}

TEST(Receipt, ACustomerChecksItsLeg) {
  auto keys = pp::crypto::MlDsa::GenerateKeyPairFromSeed(pp::crypto::ByteVector(32, 5));
  ASSERT_TRUE(keys);
  const std::string publicKey(keys->public_key.begin(), keys->public_key.end());
  const std::string secretKey(keys->secret_key.begin(), keys->secret_key.end());

  const Leg payer{std::string(33, '\x02'), -300, 700, 300, std::string(32, '\x0A')};
  const Leg payee{std::string(33, '\x03'), 300, 300, 0, std::string(32, '\0')};
  Entry entry;
  entry.seq = 9;
  entry.prevHash = std::string(32, '\x01');
  entry.kind = EntryKind::Transfer;
  entry.legHashes = {payer.hash(), payee.hash()};

  auto statement = legStatement(entry, 1, payee);
  ASSERT_TRUE(statement);
  ASSERT_TRUE(statement->sign(secretKey));
  const ReceiptLeg leg{1, payee, *statement};
  EXPECT_TRUE(checkReceiptLeg(entry, leg, {publicKey}));

  auto wrongIndex = leg;
  wrongIndex.index = 0;
  EXPECT_FALSE(checkReceiptLeg(entry, wrongIndex, {publicKey}));
  auto otherKey = std::string(publicKey);
  otherKey[0] ^= 1;
  EXPECT_FALSE(checkReceiptLeg(entry, leg, {otherKey}));
  auto changed = leg;
  changed.leg.amountAfter += 1;
  EXPECT_FALSE(checkReceiptLeg(entry, changed, {publicKey}));
}
