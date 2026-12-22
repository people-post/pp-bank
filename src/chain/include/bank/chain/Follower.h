#ifndef PP_BANK_CHAIN_FOLLOWER_H
#define PP_BANK_CHAIN_FOLLOWER_H

#include "bank/chain/ChainView.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pp::bank::chain {

/** The last final block the follower read. */
struct Position {
  uint64_t height{0};
  std::string hash;

  bool operator==(const Position&) const = default;
};

/** What one step read. */
struct FollowStep {
  /** The accounts the bank's bond opened as challenges in the blocks read, in order: each proven by itself next. */
  std::vector<uint64_t> challenges;
  /** Where the follower is after them; where it was when it read none. */
  Position to;
  /** Why it stops, for the operator; empty when it doesn't. Nothing was read then. */
  std::string stop;
};

/**
 * Follows the final blocks in order (projects/ledger DESIGN § 1, pp-ledger SERVICE_API § Following): none above the
 * finalized height, so a block that doesn't link to the hash it holds is a final block rewound, a stop, like an
 * equivocation or a takeover. It picks out what no program lists: the challenges the bank's bond opened. It holds no
 * state: the position is the caller's, journaled with what came from it.
 */
class Follower {
public:
  Follower(ChainView& chain, uint64_t bond);

  /** Reads at most `limit` final blocks after `at`. */
  Roe<FollowStep> step(const Position& at, size_t limit);

private:
  ChainView& chain_;
  uint64_t bond_;
};

} // namespace pp::bank::chain

#endif
