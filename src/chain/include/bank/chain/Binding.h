#ifndef PP_BANK_CHAIN_BINDING_H
#define PP_BANK_CHAIN_BINDING_H

#include "bank/chain/Deposits.h"

#include "bank/engine/Bank.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace pp::bank::chain {

/** What one tick did. */
struct BindingTick {
  /** Deposits accounted for, and the period closed, if one was. */
  size_t deposits{0};
  std::optional<uint64_t> closed;
  /** The deposits not final yet, by number: shown pending. */
  std::vector<VaultDeposit> pending;
  /** Why the bank stops, for the operator; empty when it doesn't. */
  std::string stop;
};

/**
 * The deposits side of the ledger binding (projects/ledger DESIGN § 1, § 2), one tick at a time on the bank's thread:
 * reads the vault from the next deposit the book holds, checking the newest it holds; accounts for each final one in
 * order; and closes the first open period once the clock is past it and a vault read at or after its start counts
 * its due deposits all in. Time is handed in.
 */
class Binding {
public:
  Binding(ChainView& chain, engine::Bank& bank);

  Roe<BindingTick> tick(int64_t nowMs, size_t limit = 64);

private:
  engine::Bank& bank_;
  Deposits deposits_;
};

} // namespace pp::bank::chain

#endif
