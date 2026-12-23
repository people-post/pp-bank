#ifndef PP_BANK_CHAIN_RENT_H
#define PP_BANK_CHAIN_RENT_H

#include "bank/chain/ChainView.h"
#include "bank/chain/Records.h"

#include "bank/engine/Bank.h"
#include "bank/engine/Book.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

/**
 * The rent ahead (projects/ledger DESIGN § 2, "Rent and fees ahead"): the series', the vault's and the bond's rent kept
 * paid `rentWeeks` past what the series needs for its next commitment (PG046), each a transfer from the bank's ledger
 * account journaled as a record (kind `rent`, its object the account and the slot it pays through). An account is
 * topped up once its rent reaches less than half the weeks ahead, back to the whole; a top-up settles once the account
 * no longer needs one, and is dead once a block past its window shows it still short.
 */
namespace pp::bank::chain {

/** How one of the bank's program accounts stands for rent. */
struct RentStanding {
  uint64_t account{0};
  std::string what;
  /** The slot its rent is paid through at least, at its rent per renewal now (the smaller any config gives). */
  uint64_t paidThrough{0};
  /** The slot the series needs it paid through for its next commitment (PG046). */
  uint64_t needs{0};

  bool operator==(const RentStanding&) const = default;
};

/** What the book says of the rent records, taken from it. */
struct RentPlan {
  /** The rent records pending, by the account each pays. */
  std::map<uint64_t, engine::RecordEffect> pending;
};

/** A top-up built for an account with none pending: journaled before its first send. */
struct BuiltRent {
  uint64_t account{0};
  /** The slot it pays through, and its account's proven slot when built: the record's object with the account. */
  uint64_t through{0};
  uint64_t provenSlot{0};
  BuiltRecord record;
};

/** What a read of the accounts found, and the top-ups built from it: no bank held. */
struct RentRead {
  /** The block the accounts were read at: `settle` is journaled once it is final (`UntilFinal`). */
  ReadAt at;
  std::vector<Settle> settle;
  std::vector<BuiltRent> built;
  std::vector<RentStanding> standing;
  /** The ledger account's native balance. */
  uint64_t ledgerBalance{0};
  /** What the operator must see to: an account short of what the series needs, the ledger account running low. */
  std::vector<std::string> alarms;
};

/**
 * A rent record's object: the account it pays, the slot it pays through and the slot the account was proven at when it
 * was built, which no two of an account's top-ups share (projects/ledger DESIGN § 2, "A record's id, window and fee,
 * exactly").
 */
std::string rentObject(uint64_t account, uint64_t through, uint64_t provenSlot);
/**
 * The account a rent record's object pays, also of one journaled before as the account and the slot alone; none for
 * one that isn't a rent object.
 */
std::optional<uint64_t> rentAccountOf(std::string_view object);

class Rent {
public:
  Rent(ChainView& chain, uint64_t series, LedgerSigner signer, std::string genesisHash, uint64_t rentWeeks);

  static RentPlan plan(const engine::Book& book);
  /** The accounts read for `plan`, top-ups built for those short with none pending, at the bank's `nowS`. */
  Roe<RentRead> read(const RentPlan& plan, int64_t nowS);
  /** Settles and journals what `read` found; the records to send after. */
  static Roe<std::vector<engine::RecordEffect>> apply(engine::Bank& bank, const RentRead& read);
  /** Sends `records` as they are. */
  std::vector<SendResult> send(const std::vector<engine::RecordEffect>& records);

private:
  ChainView& chain_;
  uint64_t series_;
  LedgerSigner signer_;
  std::string genesisHash_;
  uint64_t rentWeeks_;
};

} // namespace pp::bank::chain

#endif
