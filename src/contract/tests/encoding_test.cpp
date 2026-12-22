#include "bank/contract/Encoding.h"

#include <gtest/gtest.h>

using namespace pp::bank::contract;

TEST(Encoding, I64IsTwosComplementBigEndian) {
  EXPECT_EQ(i64Bytes(-1), std::string(8, '\xFF'));
  EXPECT_EQ(i64Bytes(1), std::string("\0\0\0\0\0\0\0\x01", 8));
  EXPECT_EQ(i64Of(static_cast<uint64_t>(int64_t{-42})), -42);
}

TEST(Encoding, Base64UrlRoundTripsAndRefusesOtherForms) {
  for (const std::string& bytes :
       {std::string(), std::string("f"), std::string("fo"), std::string("foo"), std::string("\xFB\xFF", 2)}) {
    EXPECT_EQ(fromBase64Url(base64Url(bytes)), bytes);
  }
  EXPECT_EQ(base64Url(std::string("\xFB\xFF", 2)), "-_8");
  EXPECT_FALSE(fromBase64Url("Zm9v=")); // padding
  EXPECT_FALSE(fromBase64Url("+/8"));   // standard alphabet
  EXPECT_FALSE(fromBase64Url("Zg="));   // padding
  EXPECT_FALSE(fromBase64Url("Zh"));    // bits left over
  EXPECT_FALSE(fromBase64Url("Z"));     // one character can't be a byte
}

TEST(Encoding, DecimalStringsAreCanonical) {
  EXPECT_EQ(fromDecimal("0"), 0u);
  EXPECT_EQ(fromDecimal("18446744073709551615"), UINT64_MAX);
  EXPECT_FALSE(fromDecimal("18446744073709551616"));
  EXPECT_FALSE(fromDecimal("01"));
  EXPECT_FALSE(fromDecimal(""));
  EXPECT_FALSE(fromDecimal("-1"));
  EXPECT_FALSE(fromDecimal("1 "));
}
