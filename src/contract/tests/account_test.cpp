#include "bank/contract/Account.h"
#include "bank/contract/PaymentNote.h"

#include <gtest/gtest.h>

using namespace pp::bank::contract;

TEST(Account, TextRoundTrips) {
  const auto id = AccountId::ofKey(std::string(1952, '\x07'));
  EXPECT_EQ(id.bytes().size(), 32u);
  EXPECT_EQ(id.text().size(), 8u + 43u);
  EXPECT_EQ(AccountId::parse(id.text()), id);
  EXPECT_FALSE(AccountId::parse("wallet:" + id.text().substr(8)));
  EXPECT_FALSE(AccountId::parse("account:AAAA"));
  EXPECT_FALSE(AccountId::fromBytes(std::string(31, '\0')));
}

TEST(Account, KeySeedDependsOnTheSeries) {
  const std::string seed(32, '\x01');
  EXPECT_EQ(accountKeySeed(seed, 7).size(), 32u);
  EXPECT_NE(accountKeySeed(seed, 7), accountKeySeed(seed, 8));
}

TEST(Account, StatesAreDerivedAndApart) {
  const std::string seed(32, '\x01');
  EXPECT_EQ(accountState(seed, 7, 0), accountState(seed, 7, 0));
  EXPECT_NE(accountState(seed, 7, 0), accountState(seed, 7, 1));
  EXPECT_NE(accountState(seed, 7, 0), accountState(seed, 8, 0));
  EXPECT_NE(holdState(seed, 7, "k"), holdState(seed, 7, "l"));
  EXPECT_NE(holdState(seed, 7, ""), accountState(seed, 7, 0));
}

TEST(Account, WalletIds) {
  EXPECT_TRUE(isWalletId("wallet:a"));
  EXPECT_TRUE(isWalletId("wallet:" + std::string(120, 'x')));
  EXPECT_FALSE(isWalletId("wallet:" + std::string(121, 'x')));
  EXPECT_FALSE(isWalletId("wallet:"));
  EXPECT_FALSE(isWalletId("wallet:a b"));
  EXPECT_FALSE(isWalletId("account:a"));
}

TEST(PaymentNote, RoundTripsAndRefusesMalformedFields) {
  PaymentNote note{42, std::string(32, '\x02'), 1500, std::string(32, '\x03'), std::nullopt};
  auto read = PaymentNote::fromJson(note.toJson());
  ASSERT_TRUE(read);
  EXPECT_EQ(read->series, 42u);
  EXPECT_EQ(read->authId, note.authId);
  EXPECT_EQ(read->credited, 1500u);
  EXPECT_EQ(read->nonce, note.nonce);
  EXPECT_EQ(note.creditId(), std::string(1, '\x01') + note.authId);
  EXPECT_FALSE(PaymentNote::fromJson(R"({"series":42,"auth_id":"","credited":"1","nonce":""})"));
  EXPECT_FALSE(PaymentNote::fromJson("[]"));
  EXPECT_FALSE(read->payer);

  note.payer = AccountId::ofKey(std::string(1952, '\x04'));
  auto withPayer = PaymentNote::fromJson(note.toJson());
  ASSERT_TRUE(withPayer);
  EXPECT_EQ(withPayer->payer, note.payer);
}
