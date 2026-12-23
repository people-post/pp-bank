#ifndef PP_BANK_ENGINE_RECORDS_H
#define PP_BANK_ENGINE_RECORDS_H

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

/**
 * The ledger records the bank sends (projects/ledger DESIGN § 2, "Every record once, and known"): each is journaled,
 * its signed bytes with it, before its first send, and settled once: in a block, or dead when its window is past
 * without it. The engine keeps them as bytes; what they say is the ledger binding's.
 */
namespace pp::bank::engine {

/** What a record is for: the tag its id is derived under. */
enum class RecordKind : uint8_t {
  /** The series' commitment of a period; its object is the period (u64). */
  Commit = 1,
  /** A vault `return` of a deposit; its object is the deposit's number (u64). */
  Return = 2,
  /** A vault `withdraw` proposing a payout; its object is the debit (`debitOf`). */
  Payout = 3,
  /** A challenge's answer; its object is the challenge's account (u64). */
  Answer = 4,
  /** Rent paid ahead to a program account; its object is the account and the slot it pays through (two u64). */
  Rent = 5,
  /** A program account made by the setup (the series, the vault, the bond); its object is the account id (u64). */
  Setup = 6,
  /** A vault `pay` of a payout it owes; its object is the payout's number (u64). */
  Pay = 7,
  /** The vault's `close` over the final commitment, once the bank has closed; its object is the vault (u64). */
  Close = 8,
  /** The bond's `release`, once its vault is closed; its object is the bond (u64). */
  Release = 9,
  /** A vault `refund` of a deposit the final commitment doesn't count; its object is the deposit's number (u64). */
  Refund = 10,
};

/** A kind the bank knows. */
bool knownRecordKind(uint8_t kind);

/**
 * The record's idempotency id: the first 8 bytes (big-endian) of `H("pp-bank/record-id/v1" ‖ u8 kind ‖ object)`,
 * never 0 (the chain checks nothing for 0). A record rebuilt for the same thing has the same id, so the chain refuses
 * it beside the first; two kinds never share one.
 */
uint64_t recordId(RecordKind kind, std::string_view object);

/** A u64 object's bytes (big-endian), for the kinds whose object is a number. */
std::string objectOf(uint64_t value);
/** The number a u64 object holds; nothing for one that isn't 8 bytes. */
std::optional<uint64_t> numberOf(std::string_view object);

} // namespace pp::bank::engine

#endif
