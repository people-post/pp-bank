#ifndef PP_BANK_CONTRACT_JOURNAL_H
#define PP_BANK_CONTRACT_JOURNAL_H

#include "common/ResultOrError.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

/**
 * The journal's entry (pp-specs contracts/bank FORMATS § 4, BA005): what changed, by leaf, hashed into one chain.
 */
namespace pp::bank::contract {

enum class EntryKind : uint8_t {
  Deposit = 1,
  Transfer = 2,
  Hold = 3,
  Capture = 4,
  Release = 5,
  Refund = 6,
  Settle = 7,
  Withdraw = 8,
  PayoutPaid = 9,
  PayoutRefused = 10,
  PayoutRedirected = 11,
  ReturnExcess = 12,
  Move = 13,
};

/** A kind this version knows. */
bool isEntryKind(uint8_t kind);
/** The payout entries (9 to 11) change no leaf. */
bool changesLeaves(EntryKind kind);

/**
 * A leaf an entry changes: by how much, and the leaf after it, as its leaf statement names it (§ 5):
 * `LenBytes leaf_key ‖ i64 delta ‖ u64 amount_after ‖ u64 debited_after ‖ Bytes32 last_auth`.
 */
struct Leg {
  constexpr static size_t MAX_LEAF_KEY_BYTES = 128;

  std::string leafKey;
  int64_t delta{0};
  uint64_t amountAfter{0};
  uint64_t debitedAfter{0};
  /** 32 bytes: the authorization the leaf applied last (zeros for none). */
  std::string lastAuth;

  std::string encode() const;
  /** `H("pp-bank/leg/v1" ‖ leg)`. */
  std::string hash() const;
  /** Exactly one leg, or why not. */
  static ResultOrError<Leg, RoeErrorBase> decode(std::string_view bytes);
  /** A key of 1 to 128 bytes, a 32-byte `last_auth`, amounts at most 2^63 - 1. */
  ResultOrError<void, RoeErrorBase> checkShape() const;

  bool operator==(const Leg&) const = default;
};

/**
 * An entry's body: `u64 seq ‖ Bytes32 prev_hash ‖ u8 kind ‖ u32 leg_count ‖ leg_hash × leg_count ‖ LenUtf8 key ‖
 * LenUtf8 reference ‖ i64 time_ms`.
 */
struct Entry {
  constexpr static size_t MAX_LEGS = 16;
  /** `seq · 16 + 15` stays below 2^64. */
  constexpr static uint64_t MAX_SEQ = (uint64_t{1} << 60) - 1;
  constexpr static size_t MAX_KEY_BYTES = 128;
  constexpr static size_t MAX_REFERENCE_BYTES = 256;

  uint64_t seq{0};
  /** 32 bytes: the previous entry's hash, zeros before the first. */
  std::string prevHash;
  EntryKind kind{EntryKind::Transfer};
  /** 32 bytes each. */
  std::vector<std::string> legHashes;
  /** The caller's idempotency key (BA004), UTF-8. */
  std::string key;
  /** The hold's reference, the promise's id, the deposit's or the payout's number, or empty; UTF-8. */
  std::string reference;
  /** UTC Unix milliseconds. */
  int64_t timeMs{0};

  std::string body() const;
  /** `entry_hash = H("pp-bank/entry/v1" ‖ body)`. */
  std::string hash() const;
  /** Exactly one body, or why not. */
  static ResultOrError<Entry, RoeErrorBase> decode(std::string_view body);
  /**
   * `seq` from 1 to MAX_SEQ; a 32-byte `prev_hash`; a known kind; no leg for a payout entry, 1 to 16 for the others,
   * each 32 bytes; a key and a reference within their sizes.
   */
  ResultOrError<void, RoeErrorBase> checkShape() const;

  bool operator==(const Entry&) const = default;
};

} // namespace pp::bank::contract

#endif
