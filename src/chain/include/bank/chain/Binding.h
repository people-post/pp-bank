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
  /** As `DepositsRead::everyPiece`: the stop holds for every piece of the link. */
  bool everyPiece{false};
};

/**
 * The deposits side of the ledger binding (projects/ledger DESIGN § 1, § 2): reads the vault from the next deposit the
 * book holds, checking the newest it holds; accounts for each final one in order; and closes the first open period
 * once the clock is past it and a vault read at or after its start counts its due deposits all in. Time is handed in.
 *
 * A step is three parts, so a host reads the chain without holding the bank (projects/host DESIGN § 2): `plan` from
 * the book, `read` from the chain, `apply` to the bank. Only the binding moves the book's deposits and periods, so a
 * plan still holds when its read applies; one that doesn't is refused.
 */
class Binding {
public:
  Binding(ChainView& chain, uint64_t vault);

  /** What to read next, from the book alone: no I/O. */
  static DepositsAsk plan(const engine::Book& book, int64_t nowMs, size_t limit = 64);
  /** The vault read for `ask`: the chain's time, no bank. */
  Roe<DepositsRead> read(const DepositsAsk& ask);
  /** `read` applied to `bank`: the final deposits accounted for, the period closed when its count is in. */
  static Roe<BindingTick> apply(engine::Bank& bank, const DepositsAsk& ask, const DepositsRead& read, int64_t nowMs);

  /** The three in one, for a caller that holds the bank throughout. */
  Roe<BindingTick> tick(engine::Bank& bank, int64_t nowMs, size_t limit = 64);

private:
  Deposits deposits_;
};

} // namespace pp::bank::chain

#endif
