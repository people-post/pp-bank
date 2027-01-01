#ifndef PP_BANK_CHAIN_RECORDS_H
#define PP_BANK_CHAIN_RECORDS_H

#include "bank/chain/ChainView.h"

#include "bank/engine/Book.h"
#include "bank/engine/Records.h"

#include "ledger/chain/Types.h"

#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <vector>

/**
 * The records the bank sends, built (projects/ledger DESIGN § 2, "A record's id, window and fee, exactly"): each a
 * program call by the bank's ledger account, its id the engine's (`engine::recordId`, from what it is for), its window
 * and fee from the chain's config as the authority proof shows it (ChainView::config), signed by the ledger key and packed as a node
 * takes it. The engine journals the bytes before the first send (`engine::RecordEffect`).
 */
namespace pp::bank::chain {

/**
 * How long a record's window lasts at most: a record not in a block by its end is dead and built again, and the series'
 * period and deadline must hold finality twice and a window (DESIGN § 2), so a day's window would ask days of them.
 */
constexpr int64_t RECORD_WINDOW_SECONDS = 3600;

/** What the chain's config asks of a record. */
struct RecordRules {
  std::string networkId;
  /** The window's length, in seconds: RECORD_WINDOW_SECONDS, or the network's maximum when shorter (the shorter of
   *  the two configs with a change pending). */
  int64_t windowSeconds{0};
  /** The configs in force (the one, and the pending one): a fee is the larger either asks. */
  std::vector<ledger::BlockChainConfig> configs;
};

Roe<RecordRules> recordRulesOf(const ChainConfig& config);

/**
 * Empty when `clock`, the slot scale the book places its own clock on, is the chain's: its genesis time and slot length
 * in the config in force and in one pending (fixed at genesis, so the same). Else the stop, naming both: a scale not
 * the chain's places every period wrong (pp-specs outside-time § 3: the scale is checked against the proven config).
 */
std::string slotScaleStop(const engine::SlotClock& clock, const ChainConfig& config);

/** The bank's ledger account and its key (raw ML-DSA-65). */
struct LedgerSigner {
  uint64_t account{0};
  std::string publicKey;
  std::string secretKey;
};

/** What the chain says of the bank's ledger key, read holding nothing. */
struct SignerRead {
  /** The series' owner, whose one key is the bank's: set when it is. */
  std::optional<LedgerSigner> signer;
  /** The series isn't on the chain yet (the operator's setup makes it): nothing is signed until it is. */
  std::string waits;
  /** The owner's keys are not the bank's ledger key alone: another could commit for the bank. */
  std::string stop;
};

/**
 * The bank's ledger account (projects/ledger DESIGN § 2, "The ledger key"): the owner of `series`, whose one key, one
 * signature, must be `publicKey`.
 */
Roe<SignerRead> readSigner(ChainView& chain, uint64_t series, const std::string& publicKey,
                           const std::string& secretKey);

/** A program and one of its methods: a frame a call runs, which the chain charges its cost (`programs.costOf`). */
struct Frame {
  uint64_t program{0};
  uint16_t method{0};
};

/**
 * A program call to make: what it is for (the engine's kind and object), the call, and what its fee must cover. A node
 * prices a call by its arguments and the effects it fills in when it runs it (pp-ledger's ProgramTxHandler: the size
 * fee on both, plus each frame's cost), so the adapter that makes a call states the most its effects can take.
 */
struct CallRecord {
  engine::RecordKind kind{engine::RecordKind::Commit};
  std::string object;
  uint64_t account{0};
  uint64_t program{0};
  uint16_t method{0};
  std::string args;
  /** Native tokens the call pays into the account (a late commitment's fee). */
  uint64_t amount{0};
  /** The packed ProgramEffects' bytes at most (`effectsBound`). */
  size_t effectsBytes{0};
  /** Every frame the call runs, its own first; nested calls after. */
  std::vector<Frame> frames;
  /** The ids the call may make accounts at, in order (a vault's `close`: its distributions). */
  std::vector<uint64_t> newAccountIds;
  /**
   * Each account the call may make, at its largest (its `held` and amounts at full width): the fee carries each one's
   * charge (its rent fee and the new-account fee); `effectsBytes` counts each one's first record (`createdBound`).
   */
  std::vector<ledger::ProgramAccount> made;
};

/** A storage write a call may make: its key, and the bytes it writes. */
struct WriteBound {
  std::string key;
  size_t bytes{0};
};

/**
 * The packed size of a call's effects at their largest, `accounts` the storage writes of each account it touches: each
 * with a native delta and `held` as well, every number at full width.
 */
size_t effectsBound(const std::vector<std::vector<WriteBound>>& accounts);

/** The packed size of the effects' part for an account the call makes: its whole first record, a delta and `held`. */
size_t createdBound(const ledger::ProgramAccount& account);

/** A record built: what the engine journals before its first send. */
struct BuiltRecord {
  /** Signed and packed: ChainView::send's bytes. */
  std::string bytes;
  /** engine::recordId(kind, object). */
  uint64_t id{0};
  /** Its window's end (Unix seconds). */
  int64_t untilSec{0};
};

/**
 * buildRecord's error code when a config in force refuses the call's fee from the config alone (its bytes above
 * `maxCustomMetaSize`, say): the same every read, so the step stops rather than tries again.
 */
constexpr int32_t E_CHAIN_REFUSES = 1;

/** `call` by `signer`, its window opening a minute before `nowS`. */
Roe<BuiltRecord> buildRecord(const RecordRules& rules, const std::string& genesisHash, const LedgerSigner& signer,
                             const CallRecord& call, int64_t nowS);

/** The stop for `what`'s record when `error` is E_CHAIN_REFUSES; empty for any other error. */
std::string refusedStop(const std::string& what, const RoeErrorBase& error);

/** A pending record to settle. */
struct Settle {
  uint64_t id{0};
  engine::SettledEffect::Outcome outcome{engine::SettledEffect::Outcome::Included};
  uint64_t height{0};

  bool operator==(const Settle&) const = default;
};

/**
 * The pending records to send at `nowS` (DESIGN § 2, "Settled on final reads"): none the newest read shows settled
 * (`shown`: in a block, or dead), which waits for its block to be final, and none past its window (the chain would
 * refuse it), which waits to be settled dead.
 */
std::vector<engine::RecordEffect> stillOpen(std::vector<engine::RecordEffect> records, const std::vector<Settle>& shown,
                                            int64_t nowS);

/** A withdrawal the vault holds a payout of. */
struct Withdrawn {
  uint64_t seq{0};
  uint64_t payout{0};

  bool operator==(const Withdrawn&) const = default;
};

/** The block a read was proven at. */
struct ReadAt {
  uint64_t height{0};
  std::string hash;

  bool operator==(const ReadAt&) const = default;
};

/** What a read concluded of the bank's records, withdrawals and challenges: what the engine journals once final. */
struct Concluded {
  std::vector<Settle> settle;
  std::vector<Withdrawn> withdrawn;
  /** Challenges of the bank's bond no longer open. */
  std::vector<uint64_t> ended;

  bool empty() const { return settle.empty() && withdrawn.empty() && ended.empty(); }
  bool operator==(const Concluded&) const = default;
};

/**
 * Conclusions held until final (projects/ledger DESIGN § 2, "Settled on final reads"). A read is proven at the newest
 * block, which a rewind above finality may still undo; what it shows done stops a record being sent or built again at
 * once, but the engine journals it, for good, only once the read's block is final and still the chain's. Each read's
 * conclusions wait in order; one whose block was rewound is dropped, as a later read concludes again from the chain
 * as it is. Memory only: after a restart the reads conclude again.
 */
class UntilFinal {
public:
  /** Holds what a read at `at` concluded, unless it is nothing or what the newest held read concluded. */
  void offer(const ReadAt& at, Concluded concluded);
  /**
   * What every held read concluded whose block is now final (at most `finalized`) and still the chain's, oldest
   * first, each dropped once taken or rewound.
   */
  Roe<Concluded> take(ChainView& chain, uint64_t finalized);
  size_t held() const { return held_.size(); }

private:
  std::deque<std::pair<ReadAt, Concluded>> held_;
};

} // namespace pp::bank::chain

#endif
