#ifndef PP_BANK_CHAIN_CHAINVIEW_H
#define PP_BANK_CHAIN_CHAINVIEW_H

#include "ledger/chain/Types.h"
#include "ledger/ledger/Account.h"
#include "ledger/ledger/Ledger.h"

#include "common/ResultOrError.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

/**
 * What the bank reads from the chain and sends to it (projects/ledger DESIGN § 1): behind this interface so the
 * follower, the anchor, the payouts and the answers are tested against a test chain or a script. Every read that
 * decides money is checked here, not taken on a node's word (DESIGN § 2, "Proven reads for money").
 */
namespace pp::bank::chain {

template <typename T>
using Roe = ResultOrError<T, RoeErrorBase>;

/** The chain as its relay last answered, checked (pp-ledger SERVICE_API § Following). */
struct ChainStatus {
  /** The signed tip's height: every block up to it can be read checked. */
  uint64_t tip{0};
  /**
   * The highest block final by the chain's own rule (pp-ledger PROGRAMS § 9.3, FN007), never the relay's word alone:
   * under the checked tip, its `finalAt` at or before the start of the tip's slot. And that block's slot: a block at
   * or below it is final, as is a deposit or a call made there.
   */
  uint64_t finalized{0};
  uint64_t finalizedSlot{0};
  /** The relay's `finalizedHeight`, shown beside it: below `finalized`, the relay is behind or wrong. */
  uint64_t relayFinalized{0};
  /** Why the bank stops for its operator: an equivocation, a takeover under way; empty when none. */
  std::string stop;
};

/**
 * The chain's config at the signed tip's epoch, as the authority proof shows it (DESIGN § 2): the one in force, and
 * an update waiting for its epoch when one is.
 */
struct ChainConfig {
  ledger::BlockChainConfig inForce;
  std::optional<ledger::PendingChainConfig> pending;
};

/** An account proven against a checked block: none (no wallet) when it isn't there. */
struct ProvenAccount {
  /** The block the proof is against, and its slot and epoch: what "final" and "in force" are measured at. */
  uint64_t block{0};
  uint64_t slot{0};
  uint64_t epoch{0};
  /** That block's hash, as checked under the signed tip: whether the block is still the chain's once final. */
  std::string blockHash;
  /** Its balances, as the proof's leaf holds them. */
  std::optional<ledger::Wallet> wallet;
  /** Its attachment (`UserAccount.meta`), which hashes to the leaf's: a program's state. */
  std::string attachment;
};

/** What a send came to. */
enum class Sent : uint8_t {
  /** The node took it; it is in a block once the follower sees it. */
  Taken = 1,
  /** The chain holds a record of this sender with this id in its window: done, once. */
  Duplicate = 2,
  /** Refused for good: the message says why. */
  Refused = 3,
  /** Not answered (busy, unreachable): the same bytes go again later. */
  Unanswered = 4,
};

struct SendResult {
  Sent sent{Sent::Unanswered};
  std::string message;
  /**
   * Refused, and the node named the record itself: pp-ledger's E_TX_INVALID (it never admits these bytes) or
   * E_TX_REFUSED (the chain's rules at its state). The node's word, not a proof (DESIGN § 2, "A refusal is a node's
   * word; the stop is the bank's"); a node before pp-ledger lib-v7.6.0 names none.
   */
  bool named{false};
};

class ChainView {
public:
  virtual ~ChainView() = default;

  /**
   * The status, its tip signed and checked under the authority the bank checked from block 0, and the highest final
   * block by the chain's own rule under it (the relay's word only where to look first).
   */
  virtual Roe<ChainStatus> status() = 0;
  /**
   * The blocks from `from` up to the tip the last status() checked, at most `limit`, oldest first: each hashing to its
   * hash and linked to the next, the chain up to that tip, and each one's records the ones its header commits. Above
   * that tip, none.
   */
  virtual Roe<std::vector<ledger::Ledger::ChainNode>> blocks(uint64_t from, size_t limit) = 0;
  /**
   * The config at the epoch of the tip the last status() checked: from pinned block 0 and the admin-signed config
   * updates since, which the authority proof carries. With no tip checked yet it checks one first, as account() does.
   */
  virtual Roe<ChainConfig> config() = 0;
  /** Account `id`, by its account proof and its attachment's hash. */
  virtual Roe<ProvenAccount> account(uint64_t id) = 0;
  /** Sends a signed record (its packed bytes), as they are: never re-signed here. */
  virtual SendResult send(const std::string& record) = 0;
};

} // namespace pp::bank::chain

#endif
