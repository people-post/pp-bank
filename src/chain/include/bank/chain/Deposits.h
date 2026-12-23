#ifndef PP_BANK_CHAIN_DEPOSITS_H
#define PP_BANK_CHAIN_DEPOSITS_H

#include "bank/chain/ChainView.h"
#include "bank/chain/Proven.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace pp::bank::chain {

/** A deposit as the vault records it (pp-ledger `vault::Deposit`), with its number. */
struct VaultDeposit {
  uint64_t number{0};
  uint64_t sender{0};
  uint64_t left{0};
  uint64_t returning{0};
  uint64_t slot{0};
  /** 32 bytes: `owned::depositReference(account, refNonce)`. */
  std::string reference;

  bool operator==(const VaultDeposit&) const = default;
};

/**
 * The newest deposit the bank holds, to check a later read against (projects/ledger DESIGN § 3, case 2): its sender,
 * slot and reference never change, and what it keeps (`left − returning`) moves only down, only by the bank's own
 * returns: between the least keep those name and its amount when first read.
 */
struct HeldDeposit {
  uint64_t number{0};
  uint64_t sender{0};
  uint64_t slot{0};
  std::string reference;
  uint64_t keepsAtLeast{0};
  uint64_t keepsAtMost{0};
};

/** What to read. */
struct DepositsAsk {
  /** The first deposit number not yet held. */
  uint64_t from{0};
  std::optional<HeldDeposit> newest;
  /** For a period's close: the count the last commitment made, and the period's start slot. */
  std::optional<uint64_t> countedFrom;
  std::optional<uint64_t> periodStart;
  size_t limit{64};
};

/** What a read found, at one proven vault. */
struct DepositsRead {
  /** The block the vault was proven at, and its slot. */
  uint64_t block{0};
  uint64_t slot{0};
  Finality finality;
  /** The final block's slot (ChainView::status): a deposit at or below it is final. */
  uint64_t finalizedSlot{0};
  /** How many deposits the vault has recorded. */
  uint64_t recorded{0};
  /** From `from`, in order, each final (credit them at `left`); with `pending`, at most `limit`. */
  std::vector<VaultDeposit> final;
  /** After those, the ones not final yet: pending, shown and not moved. */
  std::vector<VaultDeposit> pending;
  /**
   * With `countedFrom` and `periodStart` asked and the vault proven at or after the period's start: the count the
   * period's commitment must reach (`vault::dueBefore`, with the smaller finality).
   */
  std::optional<uint64_t> due;
  /** Why the bank stops, for the operator; empty when it doesn't. */
  std::string stop;
  /**
   * The stop doubts the chain (a final block rewound, the checked status's stop) or the bank's ledger key (a record of
   * it the bank did not make), not this read's own state: it holds for every piece of the link (projects/ledger DESIGN
   * § 2, "Stop, don't guess").
   */
  bool everyPiece{false};
};

/**
 * The deposits, read from the proven vault by number, not from blocks (projects/ledger DESIGN § 1): the vault keeps
 * every one the bank still has to credit or return, and `vault::dueBefore` counts them by the series' own rule.
 * Final when at or below the final block's slot by the chain's own rule (ChainView::status). It holds no state: what
 * it held is the caller's.
 */
class Deposits {
public:
  Deposits(ChainView& chain, uint64_t vault);

  Roe<DepositsRead> read(const DepositsAsk& ask);

private:
  ChainView& chain_;
  uint64_t vault_;
};

} // namespace pp::bank::chain

#endif
