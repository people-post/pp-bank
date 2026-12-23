#ifndef PP_BANK_CHAIN_ANCHOR_H
#define PP_BANK_CHAIN_ANCHOR_H

#include "bank/chain/ChainView.h"
#include "bank/chain/Records.h"
#include "bank/chain/programs/Series.h"

#include "bank/engine/Bank.h"

#include "ledger/program/Series.h"
#include "ledger/program/Tree.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace pp::bank::chain {

/** The series, its vault and its bond as the chain proves them, read holding nothing. */
struct AnchorRead {
  RecordRules rules;
  /** The series' block: what the plan settles is journaled once it is final (`UntilFinal`). */
  ReadAt at;
  /** The block the series was proven at, and when its slot starts: what a record's window is measured against. */
  uint64_t block{0};
  uint64_t slot{0};
  int64_t blockStartS{0};
  /** The status's finalized height: a return in a block above it may still be undone. */
  uint64_t finalized{0};
  ledger::program::series::Terms terms;
  ledger::program::series::State state;
  /** The vault's cover: what it holds less the payouts it owes (`vault::owed`). */
  uint64_t vaultHeld{0};
  uint64_t vaultOwed{0};
  /** How many deposits the vault has recorded, and the fewest a commitment of `state.next` counts. */
  uint64_t vaultDeposits{0};
  uint64_t depositsDue{0};
  /** The bond's `held`, which a late commitment's fee is a part of; 0 with no bond. */
  uint64_t bondHeld{0};
  /** The deepest tree a settlement splits, the least the configs in force allow. */
  uint8_t deepest{0};
  /**
   * With a bond, why the series, its bond or its vault can't pay its rent through the windows a commitment of
   * `state.next` needs (PG046): the series refuses that commitment, so none is built. Empty when each can.
   */
  std::string rentShort;
  /** The same for a final commitment of `state.next`, its bound its slot, the release delay and the check window. */
  std::string rentShortFinal;
  /**
   * Why the anchor stops (its own stop, the payouts and the close going on): a bond no longer open before the series'
   * final commitment, slashed or released, after which the series commits no more. Empty when it doesn't.
   */
  std::string stop;
};

/** What the book says to do with what was read, taken under the bank's lock. */
struct AnchorPlan {
  /** The pending commitments that are in a block, or dead. */
  std::vector<Settle> settle;
  /** Why the bank stops, for the operator; empty when it doesn't. */
  std::string stop;
  /** A commitment the bank's ledger key made with another root: the stop holds for every piece of the link. */
  bool everyPiece{false};
  /** Why nothing is built yet (a period not closed, a return not final): for `/status`; empty when nothing waits. */
  std::string waits;
  /** The closed period to commit, when one is due and none is pending; and the deposits its close counted. */
  std::shared_ptr<const engine::ClosedPeriod> period;
  uint64_t deposits{0};
  /** It is the closing period's: the series' last commitment. */
  bool final{false};
};

/** The commitment built from a plan's period, signed, holding nothing; or why the bank stops. */
struct AnchorBuilt {
  std::string stop;
  std::optional<programs::Commitment> commitment;
  BuiltRecord record;
  /** What it pays in for a late fee: all of it if late at the end of the grace, the rest comes back. */
  uint64_t pay{0};
};

/**
 * The anchor (projects/ledger DESIGN § 2, "The anchor, step by step"): each closed period's tree, committed to the
 * series. A step reads the chain holding nothing, plans from the book under the bank's lock, builds the tree and the
 * record holding nothing again, then settles and journals through the bank and sends every pending commitment, the
 * same bytes. A commitment settles by the series: in a block once it moved past the period with the bank's root; a
 * stop with another root; dead once the series is proven at a block that starts after its window without it.
 */
class Anchor {
public:
  Anchor(ChainView& chain, uint64_t series, LedgerSigner signer, std::string genesisHash);

  Roe<AnchorRead> read();
  static AnchorPlan plan(const engine::Book& book, const AnchorRead& read);
  Roe<AnchorBuilt> build(const AnchorRead& read, const AnchorPlan& plan, int64_t nowS) const;
  /** Settles and journals; the commitments to send after. */
  static Roe<std::vector<engine::RecordEffect>> apply(engine::Bank& bank, const AnchorPlan& plan,
                                                      const AnchorBuilt& built);
  /** Sends `records` as they are. */
  std::vector<SendResult> send(const std::vector<engine::RecordEffect>& records);

private:
  ChainView& chain_;
  uint64_t series_;
  LedgerSigner signer_;
  std::string genesisHash_;
};

} // namespace pp::bank::chain

#endif
