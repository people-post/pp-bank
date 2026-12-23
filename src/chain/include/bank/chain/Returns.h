#ifndef PP_BANK_CHAIN_RETURNS_H
#define PP_BANK_CHAIN_RETURNS_H

#include "bank/chain/ChainView.h"
#include "bank/chain/Records.h"

#include "bank/engine/Bank.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pp::bank::chain {

/** What the book says of the returns, taken under the bank's lock. */
struct ReturnsPlan {
  std::vector<engine::OwedReturn> owed;
  /** The return records pending, by deposit number. */
  std::map<uint64_t, engine::RecordEffect> pending;
};

/** A return record built for an owed return with none pending: journaled before its first send. */
struct BuiltReturn {
  uint64_t deposit{0};
  BuiltRecord record;
};

/** What a read of the vault found, and the records built from it: no bank held. */
struct ReturnsRead {
  /** The vault's block: `settle` is journaled once it is final (`UntilFinal`). */
  ReadAt at;
  std::vector<Settle> settle;
  std::vector<BuiltReturn> built;
  /** Why the bank stops, for the operator; empty when it doesn't. */
  std::string stop;
  /** A return the bank's ledger key made with no record of the bank's: the stop holds for every piece of the link. */
  bool everyPiece{false};
};

/** What a send of one pending record came to. */
struct ReturnSent {
  uint64_t deposit{0};
  SendResult result;
};

/**
 * The returns (projects/ledger DESIGN § 2, "A return, sent and settled"): each deposit's part the bank didn't credit,
 * sent back by the vault's `return` down to what it credited. A step plans from the book, reads the vault and builds
 * the records holding nothing, settles and journals through the bank, then sends every pending one, the same bytes.
 * A return settles by the vault: in a block once a proven vault shows the deposit keeping no more than `keep`; dead
 * once a vault is proven at a block that starts after its window without that.
 */
class Returns {
public:
  Returns(ChainView& chain, uint64_t vault, LedgerSigner signer, std::string genesisHash);

  static ReturnsPlan plan(const engine::Book& book);
  /** The vault read for `plan`, records built for the owed returns with none pending, at the bank's `nowS`. */
  Roe<ReturnsRead> read(const ReturnsPlan& plan, int64_t nowS);
  /** Settles and journals what `read` found; the records to send after. */
  static Roe<std::vector<engine::RecordEffect>> apply(engine::Bank& bank, const ReturnsRead& read);
  /** Sends `records` as they are. */
  std::vector<ReturnSent> send(const std::vector<engine::RecordEffect>& records);

private:
  ChainView& chain_;
  uint64_t vault_;
  LedgerSigner signer_;
  std::string genesisHash_;
};

} // namespace pp::bank::chain

#endif
