#include "bank/engine/Effects.h"

#include "ledger/program/Bytes.h"

#include <limits>

namespace pp::bank::engine {

namespace {

using contract::AccountId;
using ledger::program::Reader;
using ledger::program::Writer;

constexpr uint8_t KIND_OPEN = 1;
constexpr uint8_t KIND_ENTRY = 2;
constexpr uint8_t KIND_RECORD = 3;
constexpr uint8_t KIND_SETTLED = 4;
constexpr uint8_t KIND_REF = 5;
/** Every field the effects hold is far below this. */
constexpr uint64_t MAX_FIELD = uint64_t{1} << 20;

void putAccount(Writer& w, const std::optional<AccountId>& id) {
  w.u8(id ? 1 : 0);
  if (id) {
    w.lenBytes(id->bytes());
  }
}

std::optional<AccountId> takeAccount(Reader& r, bool& ok) {
  if (r.u8() == 0) {
    return std::nullopt;
  }
  auto id = AccountId::fromBytes(r.lenBytes(AccountId::BYTES));
  ok = ok && id.has_value();
  return id;
}

AccountId requiredAccount(Reader& r, bool& ok) {
  auto id = AccountId::fromBytes(r.lenBytes(AccountId::BYTES));
  ok = ok && id.has_value();
  return id ? *id : *AccountId::fromBytes(std::string(AccountId::BYTES, '\0'));
}

RoeErrorBase refused(std::string message) {
  return RoeErrorBase("effect: " + std::move(message));
}

} // namespace

std::string encodeEffect(const Effect& effect) {
  Writer w;
  if (const auto* record = std::get_if<RecordEffect>(&effect)) {
    w.u8(KIND_RECORD).u8(static_cast<uint8_t>(record->kind)).lenBytes(record->object).u64(record->id);
    w.lenBytes(record->bytes).u64(static_cast<uint64_t>(record->untilSec));
    return w.take();
  }
  if (const auto* ref = std::get_if<RefEffect>(&effect)) {
    w.u8(KIND_REF).lenBytes(ref->account.bytes()).lenBytes(ref->nonce).lenBytes(ref->reference);
    return w.take();
  }
  if (const auto* settled = std::get_if<SettledEffect>(&effect)) {
    w.u8(KIND_SETTLED).u64(settled->id).u8(static_cast<uint8_t>(settled->outcome)).u64(settled->height);
    return w.take();
  }
  if (const auto* open = std::get_if<OpenEffect>(&effect)) {
    w.u8(KIND_OPEN).lenBytes(open->account.bytes()).lenBytes(open->publicKey).lenBytes(open->state).u64(open->period);
    return w.take();
  }
  const auto& e = std::get<EntryEffect>(effect);
  w.u8(KIND_ENTRY).lenBytes(e.entry.body()).u64(e.period).u32(static_cast<uint32_t>(e.legs.size()));
  for (const auto& leg : e.legs) {
    w.u8(static_cast<uint8_t>(leg.leaf.kind)).lenBytes(leg.leaf.account).u64(leg.leaf.hold);
    w.lenBytes(leg.leg.encode()).lenBytes(leg.creditId).lenBytes(leg.statement);
  }
  putAccount(w, e.caller);
  w.lenBytes(e.callHash);
  w.u8(e.newHold ? 1 : 0);
  if (e.newHold) {
    const auto& h = *e.newHold;
    w.lenBytes(h.payer.bytes()).lenBytes(h.payee.bytes()).u64(h.expirySlot).lenBytes(h.state);
    w.lenBytes(h.releaseAhead).u64(h.releaseFee);
  }
  w.u8(e.moveState ? 1 : 0);
  if (e.moveState) {
    w.lenBytes(*e.moveState);
  }
  putAccount(w, e.payer);
  putAccount(w, e.payee);
  w.u64(e.credited).u64(e.refundOf).u64(e.payoutAmount).u64(e.payoutDestination);
  return w.take();
}

ResultOrError<Effect, RoeErrorBase> decodeEffect(std::string_view bytes) {
  Reader r(bytes);
  bool ok = true;
  const auto kind = r.u8();
  if (kind == KIND_OPEN) {
    auto account = requiredAccount(r, ok);
    auto publicKey = r.lenBytes(MAX_FIELD);
    auto state = r.lenBytes(MAX_FIELD);
    const auto period = r.u64();
    if (!ok || !r.done()) {
      return refused("not an account opened");
    }
    return Effect(OpenEffect{std::move(account), std::move(publicKey), std::move(state), period});
  }
  if (kind == KIND_RECORD) {
    const auto recordKind = r.u8();
    auto object = r.lenBytes(MAX_FIELD);
    const auto id = r.u64();
    auto bytes = r.lenBytes(MAX_FIELD);
    const auto until = r.u64();
    if (!r.done() || !knownRecordKind(recordKind) || until == 0 ||
        until > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) ||
        id != recordId(static_cast<RecordKind>(recordKind), object)) {
      return refused("not a record");
    }
    return Effect(RecordEffect{static_cast<RecordKind>(recordKind), std::move(object), id, std::move(bytes),
                               static_cast<int64_t>(until)});
  }
  if (kind == KIND_REF) {
    auto account = requiredAccount(r, ok);
    auto nonce = r.lenBytes(32);
    auto reference = r.lenBytes(32);
    if (!ok || !r.done() || nonce.size() != 32 ||
        reference != ledger::program::owned::depositReference(account.bytes(), nonce)) {
      return refused("not a reference handed out");
    }
    return Effect(RefEffect{std::move(account), std::move(nonce), std::move(reference)});
  }
  if (kind == KIND_SETTLED) {
    const auto id = r.u64();
    const auto outcome = r.u8();
    const auto height = r.u64();
    if (!r.done() || outcome < 1 || outcome > 2) {
      return refused("not a record settled");
    }
    return Effect(SettledEffect{id, static_cast<SettledEffect::Outcome>(outcome), height});
  }
  if (kind != KIND_ENTRY) {
    return refused("unknown kind");
  }
  EntryEffect e;
  auto entry = contract::Entry::decode(r.lenBytes(MAX_FIELD));
  if (!entry) {
    return refused(entry.error().message);
  }
  e.entry = std::move(entry.value());
  e.period = r.u64();
  const auto legs = r.u32();
  if (legs > contract::Entry::MAX_LEGS) {
    return refused("too many legs");
  }
  for (uint32_t i = 0; i < legs && r.ok(); ++i) {
    LegEffect leg;
    const auto refKind = r.u8();
    if (refKind < 1 || refKind > 3) {
      return refused("unknown leaf");
    }
    leg.leaf.kind = static_cast<LeafRef::Kind>(refKind);
    leg.leaf.account = r.lenBytes(AccountId::BYTES);
    leg.leaf.hold = r.u64();
    auto decoded = contract::Leg::decode(r.lenBytes(MAX_FIELD));
    if (!decoded) {
      return refused(decoded.error().message);
    }
    leg.leg = std::move(decoded.value());
    leg.creditId = r.lenBytes(MAX_FIELD);
    leg.statement = r.lenBytes(MAX_FIELD);
    e.legs.push_back(std::move(leg));
  }
  e.caller = takeAccount(r, ok);
  e.callHash = r.lenBytes(MAX_FIELD);
  if (r.u8() == 1) {
    auto payer = requiredAccount(r, ok);
    auto payee = requiredAccount(r, ok);
    HoldTerms h{std::move(payer), std::move(payee)};
    h.expirySlot = r.u64();
    h.state = r.lenBytes(MAX_FIELD);
    h.releaseAhead = r.lenBytes(MAX_FIELD);
    h.releaseFee = r.u64();
    e.newHold = std::move(h);
  }
  if (r.u8() == 1) {
    e.moveState = r.lenBytes(MAX_FIELD);
  }
  e.payer = takeAccount(r, ok);
  e.payee = takeAccount(r, ok);
  e.credited = r.u64();
  e.refundOf = r.u64();
  e.payoutAmount = r.u64();
  e.payoutDestination = r.u64();
  if (!ok || !r.done() || e.entry.legHashes.size() != e.legs.size()) {
    return refused("not an entry");
  }
  return Effect(std::move(e));
}

} // namespace pp::bank::engine
