#ifndef PP_BANK_CHAIN_LINKEDRUN_H
#define PP_BANK_CHAIN_LINKEDRUN_H

#include "bank/chain/ChainView.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pp::bank::chain {

/**
 * The block hashes checked under a signed tip: one run of consecutive heights, each block hashing to its hash and
 * linked to the one above, the top the tip's. A new tip is joined to the run by reading only the blocks above the
 * height where they agree, so a follower reading forward reads each block about twice, not once per page; a rewind
 * replaces the run above the height where the new chain meets it. It holds two hashes a height (about 200 bytes), never a
 * block, and lives in memory only: a new process walks down from its first tip again, one read a block.
 */
class LinkedRun {
public:
  using Node = ledger::Ledger::ChainNode;
  using Fetch = std::function<Roe<Node>(uint64_t height)>;

  explicit LinkedRun(Fetch fetch);

  /** Makes the run reach from `from` (or below) up to the tip `tipHeight` hashing to `tipHash`. */
  Roe<void> cover(uint64_t from, uint64_t tipHeight, const std::string& tipHash);
  /** The checked hash at `height`, if the run holds it. */
  std::optional<std::string> hashAt(uint64_t height) const;
  /** Forgets the heights below `height`: the follower reads forward. */
  void dropBelow(uint64_t height);
  /** The lowest and highest heights held; none when empty. */
  std::optional<std::pair<uint64_t, uint64_t>> span() const;

private:
  struct Link {
    std::string hash;
    std::string previous;
  };
  struct Walk {
    /** From the top down, consecutive, each checked as read. */
    std::vector<std::pair<uint64_t, Link>> links;
    /** The lowest one links to the run (or the top is the run's own). */
    bool joined{false};
  };

  /** Reads down from `top` (hashing to `topHash`) to the run or below `floor`, and checks what it read. */
  Roe<Walk> walk(uint64_t top, const std::string& topHash, uint64_t floor) const;
  void keep(const std::vector<std::pair<uint64_t, Link>>& links);

  Fetch fetch_;
  std::map<uint64_t, Link> links_;
};

} // namespace pp::bank::chain

#endif
