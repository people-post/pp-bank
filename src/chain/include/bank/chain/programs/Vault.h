#ifndef PP_BANK_CHAIN_PROGRAMS_VAULT_H
#define PP_BANK_CHAIN_PROGRAMS_VAULT_H

#include "bank/chain/Records.h"

#include "bank/engine/Book.h"

#include <cstdint>

/**
 * The vault's adapter (projects/ledger DESIGN § 1): the bank's returns, withdrawals and payments to pp-ledger's `return`,
 * `withdraw` and `pay`, and back.
 */
namespace pp::bank::chain::programs {

/** A deposit's return: what it keeps after it, the amount the bank credited (PG050). */
struct DepositReturn {
  uint64_t deposit{0};
  uint64_t keep{0};

  bool operator==(const DepositReturn&) const = default;
};

/** `return` of `vault`'s deposit down to `r.keep`: sent again, it returns nothing more. */
CallRecord returnCall(uint64_t vault, const DepositReturn& r);

/** A `return` call's arguments, read back. */
Roe<DepositReturn> returnOf(const std::string& args);

/** The debit a withdrawal pays (`debitOf(key, prevDebited)` of its authorization): the vault holds one payout a debit. */
Roe<std::string> debitOf(const engine::OwedPayout& owed);

/**
 * `withdraw` of `owed` from `vault`, its debit's statement the proof (projects/ledger DESIGN § 2, "Payouts, step by
 * step"): the vault holds one payout a debit, so sent again it is refused.
 */
Roe<CallRecord> withdrawCall(uint64_t vault, const engine::OwedPayout& owed);

/** `pay` of `vault`'s payout `number`: refused once it is no longer owed. */
CallRecord payCall(uint64_t vault, uint64_t number);

} // namespace pp::bank::chain::programs

#endif
