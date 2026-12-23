#include "bank/engine/PeriodTree.h"

#include "bank/contract/Receipt.h"

#include <algorithm>

namespace pp::bank::engine {

using ledger::program::Leaf;

std::vector<Leaf> statementLeaves(const ClosedPeriod& period) {
  std::vector<Leaf> out;
  out.reserve(period.statements.size());
  for (const ClosedPeriod::Statement& s : period.statements) {
    out.push_back(Leaf{Leaf::statementKey(contract::STATEMENT_DOMAIN, s.sequence), s.contentHash, 0});
  }
  std::sort(out.begin(), out.end(), [](const Leaf& a, const Leaf& b) { return a.key < b.key; });
  return out;
}

ResultOrError<ledger::program::Tree, RoeErrorBase> periodTree(const ClosedPeriod& period) {
  std::vector<Leaf> leaves = statementLeaves(period);
  leaves.reserve(leaves.size() + period.leaves.size());
  // The balance leaves' keys (0x02, 0x03) all sort after the statement leaves' (0x01).
  for (const OwnedLeaf& leaf : period.leaves) {
    std::string content = leaf.contentHash();
    if (content.empty()) {
      return RoeErrorBase("a leaf's credits make no list");
    }
    leaves.push_back(Leaf{leaf.key(), std::move(content), leaf.amount()});
  }
  return ledger::program::Tree::build(std::move(leaves));
}

std::optional<uint64_t> indexOf(const ledger::program::Tree& tree, const std::string& key) {
  const auto& leaves = tree.leaves();
  const auto it = std::find_if(leaves.begin(), leaves.end(), [&](const Leaf& leaf) { return leaf.key == key; });
  return it == leaves.end() ? std::nullopt : std::optional<uint64_t>(static_cast<uint64_t>(it - leaves.begin()));
}

} // namespace pp::bank::engine
