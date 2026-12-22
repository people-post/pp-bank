#include "bank/contract/Calls.h"

#include "bank/contract/Encoding.h"

#include "common/ValueJson.h"
#include "crypto/MlDsa.h"
#include "ledger/program/Bytes.h"

#include <gtest/gtest.h>

#include <vector>

using namespace pp;
using namespace pp::bank::contract;
namespace program = pp::ledger::program;

namespace {

struct Key {
  std::string publicKey;
  std::string secretKey;
};

Key keyFrom(char fill) {
  const crypto::ByteVector seed(32, static_cast<uint8_t>(fill));
  auto pair = crypto::MlDsa::GenerateKeyPairFromSeed(seed);
  EXPECT_TRUE(pair);
  return {std::string(pair->public_key.begin(), pair->public_key.end()),
          std::string(pair->secret_key.begin(), pair->secret_key.end())};
}

const Key& caller() {
  static const Key key = keyFrom('\x21');
  return key;
}

std::string filled(char c, size_t n = 32) {
  return std::string(n, c);
}

AccountId payee() {
  return AccountId::ofKey(keyFrom('\x22').publicKey);
}

std::string typedKey(const std::string& raw) {
  return std::string(1, static_cast<char>(TYPED_ML_DSA_65)) + raw;
}

/** One of each signed call, with every field set away from its default. */
std::vector<CallFields> everyCall() {
  return {
      OpenFields{typedKey(caller().publicKey), filled('\x31'), "receipt"},
      BalanceFields{},
      StatementFields{7, 100},
      DepositRefFields{filled('\x32')},
      TransferFields{"k-transfer", payee(), 1500, filled('\x33'), "auth"},
      HoldFields{"k-hold", payee(), 900, 2500, filled('\x34'), filled('\x35'), "order 12", "auth", filled('\x36'),
                 "release"},
      CaptureFields{"k-capture", 41, 1000, filled('\x37'), "auth"},
      ReleaseFields{"k-release", 41, 1500, filled('\x38'), "auth"},
      RefundFields{"k-refund", 40, 500, filled('\x39'), "auth"},
      WithdrawFields{"k-withdraw", 3000, 77, "auth"},
      MoveFields{"k-move", filled('\x3a'), 4000, filled('\x3b'), "auth"},
      ProofFields{12},
      WatchFields{},
  };
}

SignedCall signedCall(CallFields fields) {
  SignedCall call{"12D3KooWBank", AccountId::ofKey(caller().publicKey), std::move(fields), 1766361600000};
  EXPECT_TRUE(call.sign(caller().secretKey));
  return call;
}

SignedCall transfer() {
  return signedCall(TransferFields{"k-transfer", payee(), 1500, filled('\x33'), "auth"});
}

common::Object bodyOf(const SignedCall& call) {
  auto body = common::ParseObject(call.toJson());
  EXPECT_TRUE(body);
  return body.value();
}

Refusal refusalOf(CallName name, const common::Object& body, std::string_view audience = {}) {
  auto read = SignedCall::fromJson(name, common::DumpJson(body), audience);
  EXPECT_TRUE(read.isError());
  return read.isError() ? read.error().GetCode() : Refusal::Busy;
}

} // namespace

TEST(Calls, NamesRoundTrip) {
  for (uint8_t i = 0; i <= static_cast<uint8_t>(CallName::Anchors); ++i) {
    const auto call = static_cast<CallName>(i);
    EXPECT_EQ(callNamed(nameOf(call)), call);
  }
  EXPECT_FALSE(callNamed("settle"));
  EXPECT_FALSE(callNamed("Open"));
  EXPECT_FALSE(isSigned(CallName::Describe));
  EXPECT_FALSE(isSigned(CallName::Anchors));
  EXPECT_TRUE(isSigned(CallName::Watch));
}

TEST(Calls, EveryCallRoundTripsAndVerifies) {
  for (auto& fields : everyCall()) {
    const auto call = signedCall(fields);
    auto read = SignedCall::fromJson(call.call(), call.toJson());
    ASSERT_TRUE(read) << nameOf(call.call()) << ": " << read.error().message;
    EXPECT_EQ(read.value(), call) << nameOf(call.call());
    EXPECT_TRUE(read.value().verifies(caller().publicKey)) << nameOf(call.call());
    EXPECT_EQ(read.value().signedBytes(), call.signedBytes());
  }
}

TEST(Calls, SignedBytesLayout) {
  SignedCall call{"peer", AccountId::ofKey(caller().publicKey), StatementFields{5, 20}, -2};
  program::Writer w;
  w.raw("pp-bank:statement").u8(0).u8(1).lenUtf8("peer").lenUtf8(call.account.text()).u64(5).u32(20);
  w.raw(i64Bytes(-2)).u64(0);
  EXPECT_EQ(call.signedBytes(), w.bytes());

  auto ext = ExtArea::FromEntries({{0x8001, {1, 2}}});
  ASSERT_TRUE(ext);
  call.ext = ext.value();
  const auto area = call.ext.Encode();
  EXPECT_EQ(call.signedBytes().substr(w.bytes().size() - 8), std::string(area.begin(), area.end()));
}

TEST(Calls, EnvelopeTakesTheRelaysForms) {
  auto call = transfer();
  auto ext = ExtArea::FromEntries({{0x0002, {9}}});
  ASSERT_TRUE(ext);
  call.ext = ext.value();
  ASSERT_TRUE(call.sign(caller().secretKey));
  const auto body = bodyOf(call);
  EXPECT_EQ(body.getIf<int64_t>("sign_version"), 1);
  EXPECT_EQ(body.getIf<int64_t>("timestamp"), 1766361600000);
  EXPECT_EQ(body.getString("signature"), base64(call.signature));
  const auto entries = call.ext.EncodeEntries();
  EXPECT_EQ(body.getString("ext_b64"), base64(std::string(entries.begin(), entries.end())));
  // The call's own fields: decimal strings and base64url.
  EXPECT_EQ(body.getString("credited"), "1500");
  EXPECT_EQ(body.getString("nonce"), base64Url(filled('\x33')));
  EXPECT_EQ(body.getString("payee"), payee().text());

  auto read = SignedCall::fromJson(CallName::Transfer, call.toJson());
  ASSERT_TRUE(read);
  EXPECT_EQ(read.value().ext, call.ext);
  EXPECT_TRUE(read.value().verifies(caller().publicKey));
}

TEST(Calls, EmptyOptionalBytesAreLeftOut) {
  const auto call = signedCall(OpenFields{typedKey(caller().publicKey), filled('\x31'), ""});
  const auto body = bodyOf(call);
  EXPECT_FALSE(body.contains("provider_receipt"));
  EXPECT_FALSE(body.contains("ext_b64"));
  auto withEmpty = body;
  withEmpty.set("provider_receipt", std::string());
  auto read = SignedCall::fromJson(CallName::Open, common::DumpJson(withEmpty));
  ASSERT_TRUE(read);
  EXPECT_EQ(read.value(), call);
}

TEST(Calls, UnknownFieldsAreIgnored) {
  const auto call = transfer();
  auto body = bodyOf(call);
  body.set("note", std::string("later"));
  auto read = SignedCall::fromJson(CallName::Transfer, common::DumpJson(body));
  ASSERT_TRUE(read);
  EXPECT_EQ(read.value(), call);
}

TEST(Calls, AChangedFieldDoesNotVerify) {
  auto call = transfer();
  call.fields = TransferFields{"k-transfer", payee(), 1501, filled('\x33'), "auth"};
  EXPECT_FALSE(call.verifies(caller().publicKey));
  auto other = transfer();
  other.audience = "12D3KooWOther";
  EXPECT_FALSE(other.verifies(caller().publicKey));
  EXPECT_FALSE(transfer().verifies(keyFrom('\x22').publicKey));
  auto otherAlgorithm = transfer();
  otherAlgorithm.signature[0] = 2;
  EXPECT_FALSE(otherAlgorithm.verifies(caller().publicKey));
}

TEST(Calls, OpenAccountMustBeItsKeys) {
  auto open = signedCall(OpenFields{typedKey(caller().publicKey), filled('\x31'), ""});
  EXPECT_TRUE(open.accountMatchesOpenKey());
  open.account = payee();
  EXPECT_FALSE(open.accountMatchesOpenKey());
  EXPECT_FALSE(transfer().accountMatchesOpenKey());
}

TEST(Calls, RefusedInOrder) {
  const auto good = bodyOf(transfer());
  auto body = good;
  body.erase("sign_version");
  body.erase("audience");
  EXPECT_EQ(refusalOf(CallName::Transfer, body), Refusal::ClientUpgradeRequired);
  body = good;
  body.set("sign_version", int64_t{0});
  EXPECT_EQ(refusalOf(CallName::Transfer, body), Refusal::ClientUpgradeRequired);
  body.set("sign_version", int64_t{2});
  body.erase("audience");
  EXPECT_EQ(refusalOf(CallName::Transfer, body), Refusal::BankUpgradeRequired);
  body.set("sign_version", std::string("1"));
  EXPECT_EQ(refusalOf(CallName::Transfer, body), Refusal::BankUpgradeRequired);
  body.set("sign_version", 1.5);
  EXPECT_EQ(refusalOf(CallName::Transfer, body), Refusal::BankUpgradeRequired);
  // The audience before the request's form.
  body = good;
  body.erase("audience");
  body.erase("credited");
  EXPECT_EQ(refusalOf(CallName::Transfer, body), Refusal::WrongAudience);
  body.set("audience", std::string());
  EXPECT_EQ(refusalOf(CallName::Transfer, body), Refusal::WrongAudience);
  // A bank gives its own audience: a malformed request for another bank is refused for its audience.
  body.set("audience", std::string("12D3KooWOther"));
  EXPECT_EQ(refusalOf(CallName::Transfer, body), Refusal::InvalidRequest) << "no audience given: any";
  EXPECT_EQ(refusalOf(CallName::Transfer, body, *good.getString("audience")), Refusal::WrongAudience);
  EXPECT_TRUE(SignedCall::fromJson(CallName::Transfer, transfer().toJson(), transfer().audience));
}

TEST(Calls, MalformedRequestsAreInvalid) {
  const auto good = bodyOf(transfer());
  const std::vector<std::pair<std::string, common::Value>> wrong = {
      {"credited", common::Value(int64_t{1500})},
      {"credited", common::Value(std::string("01500"))},
      {"credited", common::Value(std::string("18446744073709551616"))},
      {"nonce", common::Value(base64Url(filled('\x33', 31)))},
      {"nonce", common::Value(base64(filled('\x33')))},
      {"payee", common::Value(std::string("wallet:x"))},
      {"account", common::Value(std::string("account:"))},
      {"key", common::Value(std::string())},
      {"key", common::Value(std::string(MAX_CALL_KEY_BYTES + 1, 'k'))},
      {"authorization", common::Value(std::string())},
      {"timestamp", common::Value(std::string("1766361600000"))},
      {"timestamp", common::Value(1766361600000.5)},
      {"signature", common::Value(base64Url(transfer().signature))},
      {"signature", common::Value(std::string())},
      {"ext_b64", common::Value(std::string("AAAA"))},
      {"ext_b64", common::Value(std::string("!"))},
  };
  for (const auto& [name, value] : wrong) {
    auto body = good;
    body.set(name, value);
    EXPECT_EQ(refusalOf(CallName::Transfer, body), Refusal::InvalidRequest) << name;
  }
  for (const auto* name : {"key", "payee", "credited", "nonce", "authorization", "account", "timestamp", "signature"}) {
    auto body = good;
    body.erase(name);
    EXPECT_EQ(refusalOf(CallName::Transfer, body), Refusal::InvalidRequest) << name;
  }
  // Raw text, as DumpJson would mend it: a key that isn't UTF-8 (a bad continuation, an overlong form).
  for (const std::string bad : {"\xC3\x28", "\xE0\x80\xAF", "\xED\xA0\x80"}) {
    auto text = common::DumpJson(good);
    const auto at = text.find("\"k-transfer\"");
    ASSERT_NE(at, std::string::npos);
    text.replace(at + 1, 10, bad);
    auto read = SignedCall::fromJson(CallName::Transfer, text);
    ASSERT_TRUE(read.isError());
    EXPECT_EQ(read.error().GetCode(), Refusal::InvalidRequest);
  }
  auto read = SignedCall::fromJson(CallName::Transfer, "[]");
  ASSERT_TRUE(read.isError());
  EXPECT_EQ(read.error().GetCode(), Refusal::InvalidRequest);
}

TEST(Calls, RangesAreChecked) {
  auto statement = bodyOf(signedCall(StatementFields{0, 1}));
  for (const int64_t limit : {int64_t{0}, int64_t{101}, int64_t{-1}}) {
    statement.set("limit", limit);
    EXPECT_EQ(refusalOf(CallName::Statement, statement), Refusal::InvalidRequest) << limit;
  }
  statement.set("limit", std::string("10"));
  EXPECT_EQ(refusalOf(CallName::Statement, statement), Refusal::InvalidRequest);

  auto hold = bodyOf(
      signedCall(HoldFields{"k", payee(), 1, 1, filled('\x01'), filled('\x02'), "", "auth", filled('\x03'), ""}));
  EXPECT_TRUE(SignedCall::fromJson(CallName::Hold, common::DumpJson(hold)));
  hold.set("reference", std::string(MAX_HOLD_REFERENCE_BYTES, 'r'));
  EXPECT_TRUE(SignedCall::fromJson(CallName::Hold, common::DumpJson(hold)));
  hold.set("reference", std::string(MAX_HOLD_REFERENCE_BYTES + 1, 'r'));
  EXPECT_EQ(refusalOf(CallName::Hold, hold), Refusal::InvalidRequest);

  auto open = bodyOf(signedCall(OpenFields{typedKey(caller().publicKey), filled('\x31'), ""}));
  open.set("public_key", base64Url(caller().publicKey));
  EXPECT_EQ(refusalOf(CallName::Open, open), Refusal::InvalidRequest);
  open.set("public_key", base64Url(std::string(1, '\x02') + caller().publicKey));
  EXPECT_EQ(refusalOf(CallName::Open, open), Refusal::InvalidRequest);
}

TEST(Calls, UnsignedCallsHaveNoBody) {
  auto read = SignedCall::fromJson(CallName::Describe, "{}");
  ASSERT_TRUE(read.isError());
  EXPECT_EQ(read.error().GetCode(), Refusal::Unsupported);
}

TEST(Refusals, CodesAndStatuses) {
  EXPECT_EQ(codeOf(Refusal::InvalidRequest), "invalid_request");
  EXPECT_EQ(statusOf(Refusal::InvalidRequest), 400);
  EXPECT_EQ(statusOf(Refusal::ClientUpgradeRequired), 426);
  EXPECT_EQ(statusOf(Refusal::HoldGone), 410);
  EXPECT_EQ(statusOf(Refusal::Busy), 503);
  for (uint8_t i = static_cast<uint8_t>(Refusal::WrongAudience); i <= static_cast<uint8_t>(Refusal::Busy); ++i) {
    const auto refusal = static_cast<Refusal>(i);
    EXPECT_EQ(refusalOf(codeOf(refusal)), refusal);
  }
  EXPECT_FALSE(refusalOf("relay_upgrade_required"));
  EXPECT_EQ(refusalJson(Refusal::KeyReused), R"({"error":"key_reused"})");
}
