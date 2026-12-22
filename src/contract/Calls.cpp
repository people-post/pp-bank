#include "bank/contract/Calls.h"

#include "bank/contract/Encoding.h"

#include "common/ValueJson.h"
#include "crypto/MlDsa.h"
#include "ledger/program/Bytes.h"

#include <array>
#include <type_traits>

namespace pp::bank::contract {

namespace {

using ledger::program::Writer;

constexpr size_t HASH_BYTES = 32;
constexpr std::string_view DOMAIN_PREFIX = "pp-bank:";

constexpr std::array<std::string_view, 15> NAMES = {
    "open",   "balance",  "statement", "deposit_ref", "transfer", "hold",     "capture", "release",
    "refund", "withdraw", "move",      "proof",       "watch",    "describe", "anchors",
};

using Failure = CodedFailure<Refusal>;

Failure refused(Refusal refusal, std::string detail) {
  return Failure::Of(refusal, std::move(detail));
}

Failure invalid(std::string_view field, std::string_view why) {
  return refused(Refusal::InvalidRequest, std::string(field) + ": " + std::string(why));
}

bool isUtf8(std::string_view text) {
  size_t i = 0;
  while (i < text.size()) {
    const auto lead = static_cast<uint8_t>(text[i]);
    size_t extra = 0;
    uint32_t point = 0;
    uint32_t least = 0;
    if (lead < 0x80) {
      ++i;
      continue;
    }
    if ((lead & 0xE0) == 0xC0) {
      extra = 1;
      point = lead & 0x1F;
      least = 0x80;
    } else if ((lead & 0xF0) == 0xE0) {
      extra = 2;
      point = lead & 0x0F;
      least = 0x800;
    } else if ((lead & 0xF8) == 0xF0) {
      extra = 3;
      point = lead & 0x07;
      least = 0x10000;
    } else {
      return false;
    }
    if (i + extra >= text.size()) {
      return false;
    }
    for (size_t k = 1; k <= extra; ++k) {
      const auto next = static_cast<uint8_t>(text[i + k]);
      if ((next & 0xC0) != 0x80) {
        return false;
      }
      point = (point << 6) | (next & 0x3F);
    }
    if (point < least || point > 0x10FFFF || (point >= 0xD800 && point <= 0xDFFF)) {
      return false;
    }
    i += extra + 1;
  }
  return true;
}

/** Reads the call's own fields from a body, each refusal `invalid_request` naming the field. */
class FieldReader {
public:
  explicit FieldReader(const common::Object& body) : body_(body) {}

  std::optional<Failure> failure() const { return failure_; }

  uint64_t u64(const std::string& name) {
    const auto text = string(name);
    if (!text) {
      return 0;
    }
    const auto value = fromDecimal(*text);
    if (!value) {
      fail(name, "not a decimal u64");
      return 0;
    }
    return *value;
  }

  uint32_t u32(const std::string& name, uint32_t least, uint32_t most) {
    if (failure_) {
      return 0;
    }
    const auto value = integer(name);
    if (!value || *value < least || *value > most) {
      fail(name, "not a number in range");
      return 0;
    }
    return static_cast<uint32_t>(*value);
  }

  /** base64url; `size` when the field is fixed, `optional` when it may be absent (read as empty). */
  std::string bytes(const std::string& name, std::optional<size_t> size, bool optional = false) {
    if (failure_) {
      return {};
    }
    if (optional && !body_.contains(name)) {
      return {};
    }
    const auto text = string(name);
    if (!text) {
      return {};
    }
    auto value = fromBase64Url(*text);
    if (!value || (size && value->size() != *size)) {
      fail(name, "not base64url of the right size");
      return {};
    }
    return std::move(*value);
  }

  std::string nonEmptyBytes(const std::string& name) {
    auto value = bytes(name, std::nullopt);
    if (!failure_ && value.empty()) {
      fail(name, "empty");
    }
    return value;
  }

  std::string utf8(const std::string& name, size_t least, size_t most) {
    auto text = string(name);
    if (!text) {
      return {};
    }
    if (text->size() < least || text->size() > most || !isUtf8(*text)) {
      fail(name, "out of range");
      return {};
    }
    return std::move(*text);
  }

  AccountId account(const std::string& name) {
    const auto text = string(name);
    auto id = text ? AccountId::parse(*text) : std::nullopt;
    if (!id) {
      fail(name, "not an Account ID");
      return *AccountId::fromBytes(std::string(AccountId::BYTES, '\0'));
    }
    return *id;
  }

  std::string key() { return utf8("key", 1, MAX_CALL_KEY_BYTES); }

  std::optional<int64_t> integer(const std::string& name) const {
    auto slot = body_.fields().tryGet(name);
    if (!slot) {
      return std::nullopt;
    }
    const common::Value& value = slot->get();
    if (const auto* i = std::get_if<int64_t>(&value)) {
      return *i;
    }
    if (const auto* u = std::get_if<uint64_t>(&value); u && *u <= static_cast<uint64_t>(INT64_MAX)) {
      return static_cast<int64_t>(*u);
    }
    return std::nullopt;
  }

  std::optional<std::string> string(const std::string& name) {
    if (failure_) {
      return std::nullopt;
    }
    auto value = body_.getString(name);
    if (!value) {
      fail(name, "missing or not a string");
    }
    return value;
  }

  void fail(std::string_view name, std::string_view why) {
    if (!failure_) {
      failure_ = invalid(name, why);
    }
  }

private:
  const common::Object& body_;
  std::optional<Failure> failure_;
};

CallFields readFields(CallName call, FieldReader& r) {
  switch (call) {
    case CallName::Open: {
      OpenFields f;
      f.publicKey = r.bytes("public_key", 1 + crypto::kMlDsa65PublicKeyBytes);
      if (!r.failure() && static_cast<uint8_t>(f.publicKey[0]) != TYPED_ML_DSA_65) {
        r.fail("public_key", "not a typed ML-DSA-65 key");
      }
      f.state = r.bytes("state", HASH_BYTES);
      f.providerReceipt = r.bytes("provider_receipt", std::nullopt, true);
      return f;
    }
    case CallName::Balance:
      return BalanceFields{};
    case CallName::Statement: {
      StatementFields f;
      f.after = r.u64("after");
      f.limit = r.u32("limit", 1, MAX_STATEMENT_LIMIT);
      return f;
    }
    case CallName::DepositRef:
      return DepositRefFields{r.bytes("ref_nonce", HASH_BYTES)};
    case CallName::Transfer: {
      auto key = r.key();
      auto payee = r.account("payee");
      TransferFields f{std::move(key), std::move(payee)};
      f.credited = r.u64("credited");
      f.nonce = r.bytes("nonce", HASH_BYTES);
      f.authorization = r.nonEmptyBytes("authorization");
      return f;
    }
    case CallName::Hold: {
      auto key = r.key();
      auto payee = r.account("payee");
      HoldFields f{std::move(key), std::move(payee)};
      f.expirySlot = r.u64("expiry_slot");
      f.credited = r.u64("credited");
      f.nonce = r.bytes("nonce", HASH_BYTES);
      f.holdState = r.bytes("hold_state", HASH_BYTES);
      f.reference = r.utf8("reference", 0, MAX_HOLD_REFERENCE_BYTES);
      f.authorization = r.nonEmptyBytes("authorization");
      f.releaseNonce = r.bytes("release_nonce", HASH_BYTES);
      f.release = r.bytes("release", std::nullopt, true);
      return f;
    }
    case CallName::Capture:
    case CallName::Release: {
      auto key = r.key();
      const auto hold = r.u64("hold");
      const auto credited = r.u64("credited");
      auto nonce = r.bytes("nonce", HASH_BYTES);
      auto authorization = r.nonEmptyBytes("authorization");
      if (call == CallName::Capture) {
        return CaptureFields{std::move(key), hold, credited, std::move(nonce), std::move(authorization)};
      }
      return ReleaseFields{std::move(key), hold, credited, std::move(nonce), std::move(authorization)};
    }
    case CallName::Refund: {
      RefundFields f;
      f.key = r.key();
      f.original = r.u64("original");
      f.credited = r.u64("credited");
      f.nonce = r.bytes("nonce", HASH_BYTES);
      f.authorization = r.nonEmptyBytes("authorization");
      return f;
    }
    case CallName::Withdraw: {
      WithdrawFields f;
      f.key = r.key();
      f.amount = r.u64("amount");
      f.destination = r.u64("destination");
      f.authorization = r.nonEmptyBytes("authorization");
      return f;
    }
    case CallName::Move: {
      MoveFields f;
      f.key = r.key();
      f.newState = r.bytes("new_state", HASH_BYTES);
      f.credited = r.u64("credited");
      f.nonce = r.bytes("nonce", HASH_BYTES);
      f.authorization = r.nonEmptyBytes("authorization");
      return f;
    }
    case CallName::Proof:
      return ProofFields{r.u64("period")};
    case CallName::Watch:
    case CallName::Describe:
    case CallName::Anchors:
      break;
  }
  return WatchFields{};
}

/** The call's own fields, in signing order, to bytes and to the body. */
struct FieldWriter {
  Writer& w;
  common::Object& body;

  void u64(const std::string& name, uint64_t value) {
    w.u64(value);
    body.set(name, decimal(value));
  }
  void u32(const std::string& name, uint32_t value) {
    w.u32(value);
    body.set(name, static_cast<int64_t>(value));
  }
  void raw(const std::string& name, const std::string& value) {
    w.raw(value);
    body.set(name, base64Url(value));
  }
  void lenBytes(const std::string& name, const std::string& value, bool omitEmpty = false) {
    w.lenBytes(value);
    if (!omitEmpty || !value.empty()) {
      body.set(name, base64Url(value));
    }
  }
  void lenUtf8(const std::string& name, const std::string& value) {
    w.lenUtf8(value);
    body.set(name, value);
  }

  void operator()(const OpenFields& f) {
    lenBytes("public_key", f.publicKey);
    raw("state", f.state);
    lenBytes("provider_receipt", f.providerReceipt, true);
  }
  void operator()(const BalanceFields&) {}
  void operator()(const StatementFields& f) {
    u64("after", f.after);
    u32("limit", f.limit);
  }
  void operator()(const DepositRefFields& f) { raw("ref_nonce", f.refNonce); }
  void operator()(const TransferFields& f) {
    lenUtf8("key", f.key);
    lenUtf8("payee", f.payee.text());
    u64("credited", f.credited);
    raw("nonce", f.nonce);
    lenBytes("authorization", f.authorization);
  }
  void operator()(const HoldFields& f) {
    lenUtf8("key", f.key);
    lenUtf8("payee", f.payee.text());
    u64("expiry_slot", f.expirySlot);
    u64("credited", f.credited);
    raw("nonce", f.nonce);
    raw("hold_state", f.holdState);
    lenUtf8("reference", f.reference);
    lenBytes("authorization", f.authorization);
    raw("release_nonce", f.releaseNonce);
    lenBytes("release", f.release, true);
  }
  template <CallName CALL>
  void operator()(const HoldSpendFields<CALL>& f) {
    lenUtf8("key", f.key);
    u64("hold", f.hold);
    u64("credited", f.credited);
    raw("nonce", f.nonce);
    lenBytes("authorization", f.authorization);
  }
  void operator()(const RefundFields& f) {
    lenUtf8("key", f.key);
    u64("original", f.original);
    u64("credited", f.credited);
    raw("nonce", f.nonce);
    lenBytes("authorization", f.authorization);
  }
  void operator()(const WithdrawFields& f) {
    lenUtf8("key", f.key);
    u64("amount", f.amount);
    u64("destination", f.destination);
    lenBytes("authorization", f.authorization);
  }
  void operator()(const MoveFields& f) {
    lenUtf8("key", f.key);
    raw("new_state", f.newState);
    u64("credited", f.credited);
    raw("nonce", f.nonce);
    lenBytes("authorization", f.authorization);
  }
  void operator()(const ProofFields& f) { u64("period", f.period); }
  void operator()(const WatchFields&) {}
};

std::string extBytes(const ExtArea& ext) {
  const auto area = ext.Encode();
  return {area.begin(), area.end()};
}

crypto::ByteVector bytesOf(std::string_view text) {
  return {text.begin(), text.end()};
}

} // namespace

std::string_view nameOf(CallName call) {
  return NAMES.at(static_cast<size_t>(call));
}

std::optional<CallName> callNamed(std::string_view name) {
  for (size_t i = 0; i < NAMES.size(); ++i) {
    if (NAMES[i] == name) {
      return static_cast<CallName>(i);
    }
  }
  return std::nullopt;
}

bool isSigned(CallName call) {
  return call != CallName::Describe && call != CallName::Anchors;
}

std::string SignedCall::signedBytes() const {
  Writer w;
  w.raw(DOMAIN_PREFIX).raw(nameOf(call())).u8(0).u8(SIGN_VERSION).lenUtf8(audience).lenUtf8(account.text());
  common::Object unused;
  std::visit(FieldWriter{w, unused}, fields);
  w.raw(i64Bytes(timestamp)).raw(extBytes(ext));
  return w.take();
}

std::string SignedCall::fieldBytes() const {
  Writer w;
  common::Object unused;
  std::visit(FieldWriter{w, unused}, fields);
  return w.take();
}

bool SignedCall::sign(std::string_view secretKey) {
  auto signed_ = crypto::MlDsa::Sign(bytesOf(secretKey), bytesOf(signedBytes()));
  if (signed_.isError()) {
    return false;
  }
  signature.assign(1, static_cast<char>(TYPED_ML_DSA_65));
  signature.append(signed_.value().begin(), signed_.value().end());
  return true;
}

bool SignedCall::verifies(std::string_view publicKey) const {
  if (signature.size() != 1 + crypto::kMlDsa65SignatureBytes || static_cast<uint8_t>(signature[0]) != TYPED_ML_DSA_65) {
    return false;
  }
  auto verified = crypto::MlDsa::Verify(bytesOf(publicKey), bytesOf(signedBytes()), bytesOf(signature.substr(1)));
  return verified.isOk() && verified.value();
}

bool SignedCall::accountMatchesOpenKey() const {
  const auto* open = std::get_if<OpenFields>(&fields);
  return open && open->publicKey.size() > 1 && AccountId::ofKey(open->publicKey.substr(1)) == account;
}

std::string SignedCall::toJson() const {
  Writer unused;
  common::Object body;
  std::visit(FieldWriter{unused, body}, fields);
  body.set("account", account.text());
  body.set("sign_version", static_cast<int64_t>(SIGN_VERSION));
  body.set("audience", audience);
  body.set("timestamp", timestamp);
  if (!ext.empty()) {
    const auto entries = ext.EncodeEntries();
    body.set("ext_b64", base64(std::string(entries.begin(), entries.end())));
  }
  body.set("signature", base64(signature));
  return common::DumpJson(body);
}

CodedRoe<SignedCall, Refusal> SignedCall::fromJson(CallName call, std::string_view json, std::string_view audience) {
  if (!isSigned(call)) {
    return refused(Refusal::Unsupported, std::string(nameOf(call)) + " is not a signed call");
  }
  auto parsed = common::ParseObject(std::string(json));
  if (parsed.isError()) {
    return invalid("body", "not a JSON object");
  }
  const common::Object& body = parsed.value();
  FieldReader r(body);

  // 1. The sign version.
  if (!body.contains("sign_version")) {
    return refused(Refusal::ClientUpgradeRequired, "sign_version: missing");
  }
  const auto version = r.integer("sign_version");
  if (!version) {
    return refused(Refusal::BankUpgradeRequired, "sign_version: not a whole number");
  }
  if (*version < SIGN_VERSION) {
    return refused(Refusal::ClientUpgradeRequired, "sign_version: older than 1");
  }
  if (*version > SIGN_VERSION) {
    return refused(Refusal::BankUpgradeRequired, "sign_version: newer than 1");
  }
  // 2. The audience: present, and the bank's when it gave its own.
  auto signedFor = body.getString("audience");
  if (!signedFor || signedFor->empty()) {
    return refused(Refusal::WrongAudience, "audience: missing");
  }
  if (!audience.empty() && *signedFor != audience) {
    return refused(Refusal::WrongAudience, "audience: another bank's");
  }
  // 3. The request's form.
  auto account = r.account("account");
  auto fields = readFields(call, r);
  const auto timestamp = r.integer("timestamp");
  if (!r.failure() && !timestamp) {
    r.fail("timestamp", "missing or not a whole number");
  }
  ExtArea ext;
  if (!r.failure() && body.contains("ext_b64")) {
    const auto text = body.getString("ext_b64");
    const auto entries = text ? fromBase64(*text) : std::nullopt;
    if (!entries) {
      r.fail("ext_b64", "not standard base64");
    } else {
      auto area = ExtArea::DecodeEntries(std::span(reinterpret_cast<const uint8_t*>(entries->data()), entries->size()));
      if (area.isError()) {
        r.fail("ext_b64", ExtArea::ErrName(area.error().GetCode()));
      } else {
        ext = std::move(area.value());
      }
    }
  }
  std::string signature;
  if (!r.failure()) {
    const auto text = r.string("signature");
    auto bytes = text ? fromBase64(*text) : std::nullopt;
    if (!bytes || bytes->empty()) {
      r.fail("signature", "not standard base64 of a typed signature");
    } else {
      signature = std::move(*bytes);
    }
  }
  if (auto failure = r.failure()) {
    return *failure;
  }
  return SignedCall{std::move(*signedFor), std::move(account),  std::move(fields), *timestamp,
                    std::move(ext),        std::move(signature)};
}

std::string refusalJson(Refusal refusal) {
  common::Object body;
  body.set("error", std::string(codeOf(refusal)));
  return common::DumpJson(body);
}

} // namespace pp::bank::contract
