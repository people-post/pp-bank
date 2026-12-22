#ifndef PP_BANK_CONTRACT_RECEIPT_H
#define PP_BANK_CONTRACT_RECEIPT_H

#include "bank/contract/Journal.h"

#include "common/ResultOrError.hpp"
#include "ledger/program/Statement.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/**
 * The receipt (pp-specs contracts/bank FORMATS § 5, BA004): for each leg of an account's, pp-ledger's leaf statement,
 * signed by one of the bank's receipt keys.
 */
namespace pp::bank::contract {

/** The statements' domain, inside pp-ledger's signed statement, and the series' (FORMATS § 2). */
constexpr std::string_view STATEMENT_DOMAIN = "pp-bank:balance";

/** `seq · 16 + i`: the statement's sequence for the entry's `i`-th leg. Nothing past MAX_SEQ or MAX_LEGS. */
std::optional<uint64_t> legSequence(uint64_t seq, size_t index);

/** `H("pp-ledger/leaf-statement/v1" ‖ LenBytes leaf_key ‖ u64 amount_after ‖ u64 debited_after ‖ Bytes32 last_auth
 *  ‖ Bytes32 entry_hash)`, by pp-ledger's code. */
std::string legContentHash(const Leg& leg, std::string_view entryHash);

/** The statement for the entry's `index`-th leg, unsigned. Nothing when `index` or `seq` is out of range. */
std::optional<ledger::program::Statement> legStatement(const Entry& entry, size_t index, const Leg& leg);

/** One leg of a receipt: its index in the entry, the leg, its signed statement. */
struct ReceiptLeg {
  size_t index{0};
  Leg leg;
  ledger::program::Statement statement;
};

/**
 * What the customer checks (FORMATS § 5): the entry's shape; the leg hashes to the body's `leg_hash` at its index; the
 * statement is `pp-bank:balance` at `seq · 16 + i`, its `contentHash` rebuilt from the leg and the entry's hash; and
 * it is signed by one of `receiptKeys` (raw ML-DSA-65).
 */
ResultOrError<void, RoeErrorBase> checkReceiptLeg(const Entry& entry, const ReceiptLeg& leg,
                                                  const std::vector<std::string>& receiptKeys);

} // namespace pp::bank::contract

#endif
