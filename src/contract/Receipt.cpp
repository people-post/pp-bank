#include "bank/contract/Receipt.h"

#include "ledger/program/Tree.h"

namespace pp::bank::contract {

namespace program = ledger::program;

namespace {

RoeErrorBase refused(std::string message) {
  return RoeErrorBase(std::move(message));
}

} // namespace

std::optional<uint64_t> legSequence(uint64_t seq, size_t index) {
  if (seq == 0 || seq > Entry::MAX_SEQ || index >= Entry::MAX_LEGS) {
    return std::nullopt;
  }
  return seq * Entry::MAX_LEGS + index;
}

std::string legContentHash(const Leg& leg, std::string_view entryHash) {
  return program::Leaf::leafStatementHash(leg.leafKey, leg.amountAfter, leg.debitedAfter, leg.lastAuth, entryHash);
}

std::optional<program::Statement> legStatement(const Entry& entry, size_t index, const Leg& leg) {
  const auto sequence = legSequence(entry.seq, index);
  if (!sequence) {
    return std::nullopt;
  }
  program::Statement statement;
  statement.domain = std::string(STATEMENT_DOMAIN);
  statement.sequence = *sequence;
  statement.contentHash = legContentHash(leg, entry.hash());
  return statement;
}

ResultOrError<void, RoeErrorBase> checkReceiptLeg(const Entry& entry, const ReceiptLeg& leg,
                                                  const std::vector<std::string>& receiptKeys) {
  if (auto shape = entry.checkShape(); !shape) {
    return shape.error();
  }
  if (auto shape = leg.leg.checkShape(); !shape) {
    return shape.error();
  }
  if (leg.index >= entry.legHashes.size() || entry.legHashes[leg.index] != leg.leg.hash()) {
    return refused("receipt: the leg is not the entry's");
  }
  const auto expected = legStatement(entry, leg.index, leg.leg);
  if (!expected || leg.statement.domain != expected->domain || leg.statement.sequence != expected->sequence ||
      leg.statement.contentHash != expected->contentHash) {
    return refused("receipt: the statement doesn't name this leg");
  }
  for (const auto& key : receiptKeys) {
    if (leg.statement.verify(key)) {
      return {};
    }
  }
  return refused("receipt: not signed by a receipt key");
}

} // namespace pp::bank::contract
