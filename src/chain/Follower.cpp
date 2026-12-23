#include "bank/chain/Follower.h"

#include "ledger/program/Bond.h"
#include "ledger/common/BinaryPack.hpp"

#include <algorithm>
#include <variant>

namespace pp::bank::chain {

Follower::Follower(ChainView& chain, uint64_t bond) : chain_(chain), bond_(bond) {}

Roe<FollowStep> Follower::step(const Position& at, size_t limit) {
  FollowStep out;
  out.to = at;
  auto status = chain_.status();
  if (!status) {
    return status.error();
  }
  const ChainStatus& s = status.value();
  if (!s.stop.empty()) {
    out.stop = s.stop;
    return out;
  }
  if (s.tip < at.height) {
    out.stop = "the chain's tip " + std::to_string(s.tip) + " is below block " + std::to_string(at.height) +
               ", which the bank read as final: final blocks were rewound";
    return out;
  }
  if (limit == 0 || s.finalized <= at.height) {
    return out;
  }
  auto blocks = chain_.blocks(at.height + 1, static_cast<size_t>(std::min<uint64_t>(limit, s.finalized - at.height)));
  if (!blocks) {
    return blocks.error();
  }
  if (blocks.value().empty()) {
    return out;
  }
  if (blocks.value().front().block.previousHash != at.hash) {
    out.stop = "block " + std::to_string(at.height) +
               ", which the bank read as final, is not the chain's any more: final blocks were rewound";
    return out;
  }
  std::vector<uint64_t> challenges;
  for (const auto& node : blocks.value()) {
    if (node.block.index > s.finalized) {
      break;
    }
    for (const auto& record : node.block.records) {
      if (record.type != ledger::Ledger::T_PROGRAM_CALL) {
        continue;
      }
      auto typed = record.decode();
      if (!typed) {
        // A block the beacon signed holds it: the bank's library is older than the chain.
        out.stop = "block " + std::to_string(node.block.index) +
                   " holds a program call the bank can't read (an upgrade?): " + typed.error().message;
        return out;
      }
      const auto* call = std::get_if<ledger::Ledger::TxProgramCall>(&typed.value());
      if (call == nullptr || call->toWalletId != bond_ || call->method != ledger::program::bond::M_CHALLENGE ||
          call->outcome != ledger::Ledger::TxProgramCall::OUTCOME_OK) {
        continue;
      }
      // The accounts the call made, as its effects say: a call may name ids it never makes.
      auto effects = ledger::utl::binaryUnpack<ledger::Ledger::ProgramEffects>(call->effects);
      if (!effects) {
        out.stop = "block " + std::to_string(node.block.index) +
                   " holds a challenge whose effects the bank can't read (an upgrade?): " + effects.error().message;
        return out;
      }
      for (const auto& account : effects.value().accounts) {
        if (!account.created.empty()) {
          challenges.push_back(account.id);
        }
      }
    }
    out.to = Position{node.block.index, node.hash};
  }
  out.challenges = std::move(challenges);
  return out;
}

} // namespace pp::bank::chain
