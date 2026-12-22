#ifndef PP_BANK_CHAIN_RECORDS_H
#define PP_BANK_CHAIN_RECORDS_H

#include "bank/chain/ChainView.h"

#include "ledger/chain/Types.h"

#include <cstdint>
#include <string>
#include <vector>

/**
 * The records the bank sends, built (projects/ledger DESIGN § 2, "A record's id, window and fee, exactly"): each a
 * program call by the bank's ledger account, its id derived from what it is for, its window and fee from the chain's
 * config as the genesis account proves it, signed by the ledger key and packed as a node takes it.
 */
namespace pp::bank::chain {

/** What a record is for: a byte of its derived id. Never renumbered. */
enum class RecordKind : uint8_t { Commit = 1, Return = 2, Payout = 3, Answer = 4, Rent = 5 };

/**
 * The record's idempotency id: the first 8 bytes, big-endian, of SHA-256 over `pp-bank record v1`, the kind's byte
 * and `object`'s numbers, each 8 bytes big-endian; 0 (no id) is 1.
 */
uint64_t recordId(RecordKind kind, const std::vector<uint64_t>& object);

/** What the chain's config asks of a record, from the proven genesis account. */
struct RecordRules {
  std::string networkId;
  /** The window's length, in seconds: the shorter with a change pending. */
  int64_t windowSeconds{0};
  /** The configs in force (the one, and the pending one): a fee is the larger either asks. */
  std::vector<ledger::BlockChainConfig> configs;
};

Roe<RecordRules> recordRulesOf(const ProvenAccount& genesis);

/** The bank's ledger account and its key (raw ML-DSA-65). */
struct LedgerSigner {
  uint64_t account{0};
  std::string publicKey;
  std::string secretKey;
};

/** A program call to make: what it is for, and the call. */
struct CallRecord {
  RecordKind kind{RecordKind::Commit};
  std::vector<uint64_t> object;
  uint64_t account{0};
  uint64_t program{0};
  uint16_t method{0};
  std::string args;
};

/** `call` by `signer`, its window opening a minute before `nowS`, signed and packed (ChainView::send's bytes). */
Roe<std::string> buildRecord(const RecordRules& rules, const std::string& genesisHash, const LedgerSigner& signer,
                             const CallRecord& call, int64_t nowS);

} // namespace pp::bank::chain

#endif
