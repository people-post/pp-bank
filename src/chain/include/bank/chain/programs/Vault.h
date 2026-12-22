#ifndef PP_BANK_CHAIN_PROGRAMS_VAULT_H
#define PP_BANK_CHAIN_PROGRAMS_VAULT_H

#include "bank/chain/Records.h"

#include <cstdint>

/** The vault's adapter (projects/ledger DESIGN § 1): the bank's returns to pp-ledger's `return` and back. */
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

} // namespace pp::bank::chain::programs

#endif
