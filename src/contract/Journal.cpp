#include "bank/contract/Journal.h"

#include "bank/contract/Encoding.h"

#include "ledger/program/Bytes.h"

namespace pp::bank::contract {

namespace program = ledger::program;

namespace {

constexpr std::string_view LEG_TAG = "pp-bank/leg/v1";
constexpr std::string_view ENTRY_TAG = "pp-bank/entry/v1";
constexpr size_t HASH_BYTES = 32;

RoeErrorBase refused(std::string message) {
  return RoeErrorBase(std::move(message));
}

} // namespace

bool isEntryKind(uint8_t kind) {
  return kind >= static_cast<uint8_t>(EntryKind::Deposit) && kind <= static_cast<uint8_t>(EntryKind::Move);
}

bool changesLeaves(EntryKind kind) {
  return kind != EntryKind::PayoutPaid && kind != EntryKind::PayoutRefused && kind != EntryKind::PayoutRedirected;
}

std::string Leg::encode() const {
  program::Writer w;
  w.lenBytes(leafKey).raw(i64Bytes(delta)).u64(amountAfter).u64(debitedAfter).raw(lastAuth);
  return w.take();
}

std::string Leg::hash() const {
  return program::taggedHash(LEG_TAG, encode());
}

ResultOrError<Leg, RoeErrorBase> Leg::decode(std::string_view bytes) {
  program::Reader r(bytes);
  Leg leg;
  leg.leafKey = r.lenBytes(MAX_LEAF_KEY_BYTES);
  leg.delta = i64Of(r.u64());
  leg.amountAfter = r.u64();
  leg.debitedAfter = r.u64();
  leg.lastAuth = r.raw(HASH_BYTES);
  if (!r.done()) {
    return refused("leg: not one leg");
  }
  if (auto shape = leg.checkShape(); !shape) {
    return shape.error();
  }
  return leg;
}

ResultOrError<void, RoeErrorBase> Leg::checkShape() const {
  if (leafKey.empty() || leafKey.size() > MAX_LEAF_KEY_BYTES) {
    return refused("leg: leaf key of 1 to 128 bytes");
  }
  if (lastAuth.size() != HASH_BYTES) {
    return refused("leg: last_auth of 32 bytes");
  }
  if (amountAfter > program::kMaxAmount || debitedAfter > program::kMaxAmount) {
    return refused("leg: amount out of range");
  }
  return {};
}

std::string Entry::body() const {
  program::Writer w;
  w.u64(seq).raw(prevHash).u8(static_cast<uint8_t>(kind)).u32(static_cast<uint32_t>(legHashes.size()));
  for (const auto& legHash : legHashes) {
    w.raw(legHash);
  }
  w.lenUtf8(key).lenUtf8(reference).raw(i64Bytes(timeMs));
  return w.take();
}

std::string Entry::hash() const {
  return program::taggedHash(ENTRY_TAG, body());
}

ResultOrError<Entry, RoeErrorBase> Entry::decode(std::string_view body) {
  program::Reader r(body);
  Entry entry;
  entry.seq = r.u64();
  entry.prevHash = r.raw(HASH_BYTES);
  const uint8_t kind = r.u8();
  const uint32_t legCount = r.u32();
  if (!r.ok()) {
    return refused("entry: short");
  }
  if (!isEntryKind(kind)) {
    return refused("entry: unknown kind");
  }
  entry.kind = static_cast<EntryKind>(kind);
  if (legCount > MAX_LEGS) {
    return refused("entry: more than 16 legs");
  }
  for (uint32_t i = 0; i < legCount; ++i) {
    entry.legHashes.push_back(r.raw(HASH_BYTES));
  }
  entry.key = r.lenUtf8(MAX_KEY_BYTES);
  entry.reference = r.lenUtf8(MAX_REFERENCE_BYTES);
  entry.timeMs = i64Of(r.u64());
  if (!r.done()) {
    return refused("entry: not one body");
  }
  if (auto shape = entry.checkShape(); !shape) {
    return shape.error();
  }
  return entry;
}

ResultOrError<void, RoeErrorBase> Entry::checkShape() const {
  if (seq == 0 || seq > MAX_SEQ) {
    return refused("entry: seq out of range");
  }
  if (prevHash.size() != HASH_BYTES) {
    return refused("entry: prev_hash of 32 bytes");
  }
  if (!isEntryKind(static_cast<uint8_t>(kind))) {
    return refused("entry: unknown kind");
  }
  if (changesLeaves(kind) ? (legHashes.empty() || legHashes.size() > MAX_LEGS) : !legHashes.empty()) {
    return refused("entry: legs don't fit its kind");
  }
  for (const auto& legHash : legHashes) {
    if (legHash.size() != HASH_BYTES) {
      return refused("entry: leg_hash of 32 bytes");
    }
  }
  if (key.size() > MAX_KEY_BYTES || reference.size() > MAX_REFERENCE_BYTES) {
    return refused("entry: key or reference too long");
  }
  return {};
}

} // namespace pp::bank::contract
