#ifndef PP_BANK_ENGINE_PERIOD_TREE_H
#define PP_BANK_ENGINE_PERIOD_TREE_H

#include "bank/engine/Book.h"

#include "ledger/program/Tree.h"

#include <vector>

/**
 * A closed period's tree (pp-specs contracts/bank FORMATS § 6), as the anchor commits it, an answer opens it and an
 * account's proof shows it.
 */
namespace pp::bank::engine {

/** A closed period's receipt statements as its tree's leaves: the ledger's statement leaf of each, amount none, by key. */
std::vector<ledger::program::Leaf> statementLeaves(const ClosedPeriod& period);

/** Its statement leaves, then its balance leaves, by key; or why none builds. */
ResultOrError<ledger::program::Tree, RoeErrorBase> periodTree(const ClosedPeriod& period);

/** The index of the leaf of `key` in `tree`; none when it holds none. */
std::optional<uint64_t> indexOf(const ledger::program::Tree& tree, const std::string& key);

} // namespace pp::bank::engine

#endif
