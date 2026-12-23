#ifndef PP_BANK_CHAIN_PROGRAMS_VAULT_H
#define PP_BANK_CHAIN_PROGRAMS_VAULT_H

#include "bank/chain/Records.h"

#include "bank/engine/Book.h"

#include "ledger/program/Tree.h"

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

/** What a vault's `close` is over, and what it may write. */
struct VaultClose {
  /** The final commitment's tree as the series keeps it: its root and sum, and its depth. */
  ledger::program::Node root;
  uint8_t depth{0};
  /** Its nodes at the distribution program's shard level, left to right; none when the tree fits one distribution. */
  std::vector<ledger::program::Node> shards;
  /** The level a shard's distribution pays at: the shard level, or the tree's depth when it fits one. */
  uint8_t shardDepth{0};
  /** One id for each distribution it may make: each non-empty shard node, or the root. It may make fewer, none when
   *  nothing is left to distribute; the ids it doesn't use stay free (PG051). */
  std::vector<uint64_t> ids;
  /** The payouts it may cancel (owed, of a later period than the final commitment's), and of those, returns. */
  uint64_t cancels{0};
  uint64_t returns{0};
};

/**
 * `close` of `vault` over its final commitment, a drain the vault settles itself (PG047): the distributions it may
 * make are priced in its fee at their largest. Refused once the vault is drained or closed.
 */
CallRecord closeCall(uint64_t vault, const VaultClose& close);

/** The distributions a `close` over `close` may make, in order. */
std::vector<ledger::program::Node> distributionsOf(const VaultClose& close);

/** `refund` of `vault`'s deposit `number` to its sender, once the vault is drained or closed. */
CallRecord refundCall(uint64_t vault, uint64_t number);

} // namespace pp::bank::chain::programs

#endif
