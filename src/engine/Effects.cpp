#include "bank/engine/Effects.h"

#include "ledger/program/Bytes.h"

#include <limits>

namespace pp::bank::engine {

namespace {

using contract::AccountId;
using ledger::program::Reader;
using ledger::program::Writer;

constexpr uint8_t KIND_OPEN = 1;
/** An entry as pp-bank v0.1.0 journaled it: its debit legs without their authorizations. Read, never written. */
constexpr uint8_t KIND_ENTRY_V0 = 2;
constexpr uint8_t KIND_RECORD = 3;
constexpr uint8_t KIND_SETTLED = 4;
constexpr uint8_t KIND_REF = 5;
constexpr uint8_t KIND_DEPOSIT = 6;
constexpr uint8_t KIND_CLOSE = 7;
/** An entry, each debit leg with the authorization it applied. */
constexpr uint8_t KIND_ENTRY = 8;
constexpr uint8_t KIND_WITHDRAWN = 9;
constexpr uint8_t KIND_FOLLOWED = 10;
constexpr uint8_t KIND_CHALLENGE_ENDED = 11;
constexpr uint8_t KIND_CLOSING = 12;
/** The most challenges one follower step journals: a step reads a bounded run of blocks. */
constexpr uint64_t MAX_CHALLENGES = 1 << 16;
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
  if (const auto* withdrawn = std::get_if<WithdrawnEffect>(&effect)) {
    w.u8(KIND_WITHDRAWN).u64(withdrawn->seq).u64(withdrawn->payout);
    return w.take();
  }
  if (const auto* followed = std::get_if<FollowedEffect>(&effect)) {
    w.u8(KIND_FOLLOWED)
        .u64(followed->height)
        .lenBytes(followed->hash)
        .u32(static_cast<uint32_t>(followed->challenges.size()));
    for (const uint64_t account : followed->challenges) {
      w.u64(account);
    }
    return w.take();
  }
  if (const auto* ended = std::get_if<ChallengeEndedEffect>(&effect)) {
    w.u8(KIND_CHALLENGE_ENDED).u64(ended->account);
    return w.take();
  }
  if (const auto* closing = std::get_if<ClosingEffect>(&effect)) {
    w.u8(KIND_CLOSING).u64(closing->last);
    return w.take();
  }
  if (const auto* close = std::get_if<CloseEffect>(&effect)) {
    w.u8(KIND_CLOSE).u64(close->period).u64(close->deposits);
    return w.take();
  }
  if (const auto* seen = std::get_if<DepositEffect>(&effect)) {
    const auto& d = seen->deposit;
    w.u8(KIND_DEPOSIT).u64(d.number).u64(d.sender).u64(d.slot).lenBytes(d.reference).u64(d.amount);
    putAccount(w, seen->account);
    w.u64(seen->credited).u8(seen->credit ? 1 : 0);
    if (seen->credit) {
      w.lenBytes(encodeEffect(Effect(*seen->credit)));
    }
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
    w.lenBytes(leg.leg.encode()).lenBytes(leg.creditId).lenBytes(leg.statement).lenBytes(leg.authorization);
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

const EntryEffect* entryIn(const Effect& effect) {
  if (const auto* entry = std::get_if<EntryEffect>(&effect)) {
    return entry;
  }
  if (const auto* seen = std::get_if<DepositEffect>(&effect); seen != nullptr && seen->credit) {
    return &*seen->credit;
  }
  return nullptr;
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
    auto signedBytes = r.lenBytes(MAX_FIELD);
    const auto until = r.u64();
    if (!r.done() || !knownRecordKind(recordKind) || until == 0 ||
        until > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) ||
        id != recordId(static_cast<RecordKind>(recordKind), object)) {
      return refused("not a record");
    }
    return Effect(RecordEffect{static_cast<RecordKind>(recordKind), std::move(object), id, std::move(signedBytes),
                               static_cast<int64_t>(until)});
  }
  if (kind == KIND_WITHDRAWN) {
    const auto seq = r.u64();
    const auto payout = r.u64();
    if (!r.done() || seq == 0) {
      return refused("not a withdrawal held");
    }
    return Effect(WithdrawnEffect{seq, payout});
  }
  if (kind == KIND_FOLLOWED) {
    FollowedEffect followed;
    followed.height = r.u64();
    followed.hash = r.lenBytes(MAX_FIELD);
    const uint32_t count = r.u32();
    if (count > MAX_CHALLENGES) {
      return refused("not a follower's step");
    }
    for (uint32_t i = 0; i < count && r.ok(); ++i) {
      followed.challenges.push_back(r.u64());
    }
    if (!r.done() || followed.hash.empty()) {
      return refused("not a follower's step");
    }
    return Effect(std::move(followed));
  }
  if (kind == KIND_CLOSING) {
    const auto last = r.u64();
    if (!r.done()) {
      return refused("not a closing");
    }
    return Effect(ClosingEffect{last});
  }
  if (kind == KIND_CHALLENGE_ENDED) {
    const auto account = r.u64();
    if (!r.done()) {
      return refused("not a challenge ended");
    }
    return Effect(ChallengeEndedEffect{account});
  }
  if (kind == KIND_CLOSE) {
    const auto period = r.u64();
    const auto deposits = r.u64();
    if (!r.done()) {
      return refused("not a period closed");
    }
    return Effect(CloseEffect{period, deposits});
  }
  if (kind == KIND_DEPOSIT) {
    DepositEffect seen;
    seen.deposit.number = r.u64();
    seen.deposit.sender = r.u64();
    seen.deposit.slot = r.u64();
    seen.deposit.reference = r.lenBytes(32);
    seen.deposit.amount = r.u64();
    seen.account = takeAccount(r, ok);
    seen.credited = r.u64();
    if (r.u8() == 1) {
      auto credit = decodeEffect(r.lenBytes(MAX_FIELD));
      if (!credit || !std::holds_alternative<EntryEffect>(credit.value())) {
        return refused("a deposit's credit is not an entry");
      }
      seen.credit = std::get<EntryEffect>(std::move(credit.value()));
    }
    // Credited and returned add up to the deposit (0 for one refunded before the bank read it); a credit names an
    // account and has its entry.
    if (!ok || !r.done() || seen.deposit.reference.size() != 32 || seen.credited > seen.deposit.amount ||
        (seen.credited > 0) != seen.credit.has_value() || (seen.credited > 0 && !seen.account)) {
      return refused("not a deposit accounted for");
    }
    return Effect(std::move(seen));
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
  if (kind != KIND_ENTRY && kind != KIND_ENTRY_V0) {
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
    if (kind == KIND_ENTRY) {
      leg.authorization = r.lenBytes(MAX_FIELD);
    }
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
