#ifndef PP_BANK_CHAIN_CLOSING_H
#define PP_BANK_CHAIN_CLOSING_H

#include "bank/chain/ChainView.h"
#include "bank/chain/Records.h"

#include "bank/engine/Bank.h"
#include "bank/engine/Book.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

/**
 * The close after `setup close` (projects/ledger DESIGN § 2, "Closing, step by step"): once the series' final
 * commitment has stood the vault's wait with no challenge open, the vault's `close` over it, its shard nodes from the
 * bank's own tree and a new id for each distribution it may make; once the vault is drained or closed, a `refund` of
 * each deposit the final commitment doesn't count, and the bond's `release`. Each is journaled before its first send
 * and sent again as the same bytes, settled from what the vault and the bond show, and built again once dead.
 */
namespace pp::bank::chain {

/** What the book says of the close, taken from it. */
struct ClosingPlan {
  /** The period the bank closes with; none while it isn't closing. */
  std::optional<uint64_t> last;
  /** That period as the book closed it, once it has: the final commitment's tree. */
  std::shared_ptr<const engine::ClosedPeriod> final;
  /** The close, the release and the refunds pending. */
  /**
   * The payouts the book owes that the vault doesn't hold yet: withdrawals without their payout, and returns without
   * their record in a block. After its `close` the vault takes neither, so it closes only once there are none.
   */
  size_t payoutsOwed{0};
  std::optional<engine::RecordEffect> close;
  std::optional<engine::RecordEffect> release;
  std::map<uint64_t, engine::RecordEffect> refunds;
};

/** A record built for the close: journaled before its first send. */
struct BuiltClosing {
  engine::RecordKind kind{engine::RecordKind::Close};
  std::string object;
  BuiltRecord record;
};

/** What a read of the series, the vault and the bond found, and the records built from it: no bank held. */
struct ClosingRead {
  /** The block the accounts were read at: `settle` is journaled once it is final (`UntilFinal`). */
  ReadAt at;
  std::vector<Settle> settle;
  std::vector<BuiltClosing> built;
  /** What the close waits for next, for `/status`; empty when nothing is closing. */
  std::string waits;
  /** What only the operator can mend: the series' final commitment isn't the bank's. */
  std::string stop;
  /**
   * A final commitment of the bank's ledger key the bank did not make (another period, another tree): the stop holds
   * for every piece of the link (projects/ledger DESIGN § 2, "Stop, don't guess").
   */
  bool everyPiece{false};
  /** The vault closed or drained and the bond released: nothing is left to do but pay what the vault owes. */
  bool closed{false};
};

/** The ids a vault's `close` names for `count` distributions, drawn from the vault and the record's `nowS`. */
std::vector<uint64_t> distributionIds(uint64_t vault, int64_t nowS, size_t count);

class Closing {
public:
  /** The most refunds built in one read: the rest in the next ones. */
  static constexpr size_t REFUNDS_A_READ = 32;

  Closing(ChainView& chain, uint64_t series, LedgerSigner signer, std::string genesisHash);

  static ClosingPlan plan(const engine::Book& book);
  /** The accounts read for `plan`, and the records due built at the bank's `nowS`; nothing while it isn't closing. */
  Roe<ClosingRead> read(const ClosingPlan& plan, int64_t nowS);
  /** Settles and journals what `read` found; the records to send after. */
  static Roe<std::vector<engine::RecordEffect>> apply(engine::Bank& bank, const ClosingRead& read);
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
