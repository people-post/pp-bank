#ifndef PP_BANK_CHAIN_PAYOUTS_H
#define PP_BANK_CHAIN_PAYOUTS_H

#include "bank/chain/ChainView.h"
#include "bank/chain/Records.h"

#include "bank/engine/Bank.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace pp::bank::chain {

/** What the book says of the payouts, taken under the bank's lock. */
struct PayoutsPlan {
  /** The withdrawals the vault doesn't hold yet. */
  std::vector<engine::OwedPayout> owed;
  /** The bank's pending `withdraw` records, by their debit, and `pay` records, by the payout's number. */
  std::map<std::string, engine::RecordEffect> withdrawing;
  std::map<uint64_t, engine::RecordEffect> paying;
};

/** A record built for a payout with none pending: journaled before its first send. */
struct BuiltPayoutRecord {
  engine::RecordKind kind{engine::RecordKind::Payout};
  std::string object;
  BuiltRecord record;
};

/** What a read of the vault found, and the records built from it: no bank held. */
struct PayoutsRead {
  /** The vault's block: `withdrawn` and `settle` are journaled once it is final (`UntilFinal`). */
  ReadAt at;
  std::vector<Withdrawn> withdrawn;
  std::vector<Settle> settle;
  std::vector<BuiltPayoutRecord> built;
  /** What a withdrawal waits for (its period's commitment), for `/status`; empty when none waits. */
  std::string waits;
  /** Why the bank stops, for the operator; empty when it doesn't. */
  std::string stop;
};

/**
 * The payouts (projects/ledger DESIGN § 2, "Payouts, step by step"): each withdrawal proposed to the vault by its
 * debit's statement once a commitment covers it, and every payout the vault owes paid once it is payable, the
 * withdrawals and the deposits' returns alike. A step plans from the book, reads the vault, its series and its bond and
 * builds the records holding nothing, then settles and journals through the bank and sends every pending one, the same
 * bytes. A `withdraw` settles once the vault holds a payout of its debit, whoever sent it; a `pay` once the payout is
 * no longer owed; either dead once the vault is proven at a block that starts after its window without that.
 */
class Payouts {
public:
  Payouts(ChainView& chain, uint64_t vault, LedgerSigner signer, std::string genesisHash);

  static PayoutsPlan plan(const engine::Book& book);
  Roe<PayoutsRead> read(const PayoutsPlan& plan, int64_t nowS);
  /** Settles and journals what `read` found; the records to send after. */
  static Roe<std::vector<engine::RecordEffect>> apply(engine::Bank& bank, const PayoutsRead& read);
  std::vector<SendResult> send(const std::vector<engine::RecordEffect>& records);

  /** How many `pay` records of one payout a run builds before it waits for the operator. */
  static constexpr uint32_t MAX_PAYS_UNPAID = 3;

private:
  ChainView& chain_;
  uint64_t vault_;
  LedgerSigner signer_;
  std::string genesisHash_;
  /** The `pay` records built this run, by payout number: memory only, so a restart tries again. */
  std::map<uint64_t, uint32_t> payBuilt_;
};

} // namespace pp::bank::chain

#endif
