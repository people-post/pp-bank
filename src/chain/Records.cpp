#include "bank/chain/Records.h"

#include "bank/chain/Proven.h"

#include "ledger/chain/RecordHandler.h"
#include "ledger/chain/TxFees.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/ledger/Account.h"
#include "ledger/operation/Operation.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Series.h"

#include <algorithm>
#include <limits>

namespace pp::bank::chain {

namespace {

constexpr size_t NAMED_ID_BYTES = 8;

/**
 * The least fee `call` may carry, the larger any config in force asks: the size fee on its arguments and its effects at
 * their largest, plus each frame's cost; never below what pp-ledger's minimumFeeFor asks of the record as built. A
 * config that refuses it (calculateSizeFee above `maxCustomMetaSize`, say) gives E_CHAIN_REFUSES.
 */

Roe<uint64_t> feeFor(const RecordRules& rules, const ledger::operation::Operation& op, const CallRecord& call) {
  auto typed = op.record.decode();
  if (!typed) {
    return RoeErrorBase("the record does not decode: " + typed.error().message);
  }
  uint64_t fee = 0;
  for (const auto& config : rules.configs) {
    // Each id the call names counts 8 bytes, made or not (PG051: a call makes at most the accounts it names).
    auto size = ledger::chain_tx::calculateSizeFee(
        config, call.args.size() + call.effectsBytes + NAMED_ID_BYTES * call.newAccountIds.size());
    auto record = ledger::minimumFeeFor(config, typed.value());
    if (!size || !record) {
      return RoeErrorBase(E_CHAIN_REFUSES,
                          "the record's fee: " + (size ? record.error().message : size.error().message));
    }
    uint64_t total = std::max(size.value(), record.value());
    std::vector<uint64_t> charges;
    for (const Frame& frame : call.frames) {
      charges.push_back(config.programs.costOf(frame.program, frame.method));
    }
    for (const ledger::ProgramAccount& made : call.made) {
      auto rent = ledger::chain_tx::programRentFee(config, made);
      if (!rent) {
        return RoeErrorBase(E_CHAIN_REFUSES, "the record's fee: " + rent.error().message);
      }
      charges.push_back(rent.value());
      charges.push_back(config.newAccountFee);
    }
    for (const uint64_t cost : charges) {
      if (cost > std::numeric_limits<uint64_t>::max() - total) {
        return RoeErrorBase(E_CHAIN_REFUSES, "the record's fee overflows");
      }
      total += cost;
    }
    fee = std::max(fee, total);
  }
  return fee;
}

} // namespace

size_t effectsBound(const std::vector<std::vector<WriteBound>>& accounts) {
  constexpr uint64_t WIDEST = std::numeric_limits<uint64_t>::max();
  ledger::Ledger::ProgramEffects effects;
  for (const auto& writes : accounts) {
    ledger::Ledger::ProgramEffects::Account account;
    account.id = WIDEST;
    account.deltas[0] = std::numeric_limits<int64_t>::min();
    account.held = WIDEST;
    for (const WriteBound& w : writes) {
      account.writes.push_back({w.key, WIDEST, std::string(w.bytes, '\xff')});
    }
    effects.accounts.push_back(std::move(account));
  }
  return ledger::utl::binaryPack(effects).size();
}

size_t createdBound(const ledger::ProgramAccount& account) {
  ledger::UserAccount first;
  first.meta = account.ltsToString();
  ledger::Ledger::ProgramEffects::Account created;
  created.id = std::numeric_limits<uint64_t>::max();
  created.created = first.ltsToString();
  created.deltas[0] = std::numeric_limits<int64_t>::min();
  created.held = std::numeric_limits<uint64_t>::max();
  ledger::Ledger::ProgramEffects one;
  one.accounts.push_back(std::move(created));
  return ledger::utl::binaryPack(one).size() - ledger::utl::binaryPack(ledger::Ledger::ProgramEffects{}).size();
}

Roe<RecordRules> recordRulesOf(const ChainConfig& config) {
  RecordRules rules;
  rules.networkId = config.inForce.networkId;
  rules.configs.push_back(config.inForce);
  uint64_t span = config.inForce.maxValidationTimespanSeconds;
  if (config.pending) {
    if (config.pending->config.networkId != rules.networkId) {
      return RoeErrorBase("a pending config changes the network");
    }
    rules.configs.push_back(config.pending->config);
    span = std::min(span, config.pending->config.maxValidationTimespanSeconds);
  }
  // Past a minute's opening there must be room: a window the chain caps below it takes no record.
  if (span <= 60 || span > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
    return RoeErrorBase("the chain's window of " + std::to_string(span) + " s leaves no room for a record");
  }
  rules.windowSeconds = std::min(static_cast<int64_t>(span), RECORD_WINDOW_SECONDS);
  return rules;
}

std::string slotScaleStop(const engine::SlotClock& clock, const ChainConfig& config) {
  const auto sameScale = [&](const ledger::BlockChainConfig& c) {
    constexpr int64_t MOST_S = std::numeric_limits<int64_t>::max() / 1000;
    return c.genesisTime >= 0 && c.genesisTime <= MOST_S && clock.genesisMs == c.genesisTime * 1000 &&
           c.slotDuration <= std::numeric_limits<uint64_t>::max() / 1000 && clock.slotMs == c.slotDuration * 1000;
  };
  const ledger::BlockChainConfig* other = nullptr;
  if (!sameScale(config.inForce)) {
    other = &config.inForce;
  } else if (config.pending && !sameScale(config.pending->config)) {
    other = &config.pending->config;
  }
  if (other == nullptr) {
    return {};
  }
  return "the book's slot clock (book.genesis_ms " + std::to_string(clock.genesisMs) + ", book.slot_ms " +
         std::to_string(clock.slotMs) + ") is not the chain's (genesis time " + std::to_string(other->genesisTime) +
         " s, slot length " + std::to_string(other->slotDuration) + " s): every period would be placed wrong";
}

Roe<BuiltRecord> buildRecord(const RecordRules& rules, const std::string& genesisHash, const LedgerSigner& signer,
                             const CallRecord& call, int64_t nowS) {
  namespace op = ledger::operation;
  op::Common common;
  common.networkId = rules.networkId;
  common.genesisHash = genesisHash;
  common.signers.account = signer.account;
  common.signers.publicKeys = {signer.publicKey};
  common.window = op::windowFrom(nowS, rules.windowSeconds);
  common.idempotentId = engine::recordId(call.kind, call.object);
  common.createdAt = nowS;

  // The fee is priced on the arguments and the effects, not on its own field: one build to price, one to carry it.
  auto priced =
      op::programCall(common, call.account, call.program, call.method, call.args, call.amount, call.newAccountIds, 0);
  if (!priced) {
    return RoeErrorBase("the record: " + priced.error().message);
  }
  auto fee = feeFor(rules, priced.value(), call);
  if (!fee) {
    return fee.error();
  }
  auto built = op::programCall(common, call.account, call.program, call.method, call.args, call.amount,
                               call.newAccountIds, fee.value());
  if (!built) {
    return RoeErrorBase("the record: " + built.error().message);
  }
  if (auto signedBy = op::sign(built.value(), signer.secretKey); !signedBy) {
    return RoeErrorBase("the record's signature: " + signedBy.error().message);
  }
  auto record = op::signedRecord(built.value());
  if (!record) {
    return RoeErrorBase("the record: " + record.error().message);
  }
  return BuiltRecord{ledger::utl::binaryPack(record.value()), common.idempotentId, common.window.until};
}

std::string refusedStop(const std::string& what, const RoeErrorBase& error) {
  return error.code == E_CHAIN_REFUSES ? what + ": the chain would refuse it: " + error.message : std::string();
}

Roe<SignerRead> readSigner(ChainView& chain, uint64_t series, const std::string& publicKey,
                           const std::string& secretKey) {
  namespace s = ledger::program::series;
  SignerRead out;
  const std::string what = "series " + std::to_string(series);
  auto proven = chain.account(series);
  if (!proven) {
    return proven.error();
  }
  auto program = programOf(proven.value());
  if (!program) {
    return RoeErrorBase(what + ": " + program.error().message);
  }
  if (!program.value()) {
    out.waits = what + " is not on the chain yet";
    return out;
  }
  if (program.value()->program != ledger::program::BuiltIn::SERIES) {
    out.stop = what + " is not a series";
    return out;
  }
  auto terms = s::Terms::decode(program.value()->terms);
  if (!terms) {
    return RoeErrorBase(what + ": " + terms.error().message);
  }
  const uint64_t owner = terms.value().owner;
  auto account = chain.account(owner);
  if (!account) {
    return account.error();
  }
  const auto& wallet = account.value().wallet;
  if (!wallet || wallet->publicKeys != std::vector<std::string>{publicKey} || wallet->minSignatures != 1) {
    // The ledger key is the one seed made anew beside a journal (the journal doesn't name it), so a lost one shows here.
    out.stop = what + "'s owner, account " + std::to_string(owner) +
               ", is not the bank's ledger key alone: if keys/ledger.seed was lost and made anew, restore it";
    return out;
  }
  out.signer = LedgerSigner{owner, publicKey, secretKey};
  return out;
}

std::vector<engine::RecordEffect> stillOpen(std::vector<engine::RecordEffect> records, const std::vector<Settle>& shown,
                                            int64_t nowS) {
  std::erase_if(records, [&](const engine::RecordEffect& r) {
    return r.untilSec < nowS || std::any_of(shown.begin(), shown.end(), [&r](const Settle& s) { return s.id == r.id; });
  });
  return records;
}

void UntilFinal::offer(const ReadAt& at, Concluded concluded) {
  if (concluded.empty() || (!held_.empty() && held_.back().second == concluded)) {
    return;
  }
  held_.emplace_back(at, std::move(concluded));
}

Roe<Concluded> UntilFinal::take(ChainView& chain, uint64_t finalized) {
  Concluded out;
  while (!held_.empty() && held_.front().first.height <= finalized) {
    const auto& [at, concluded] = held_.front();
    auto block = chain.blocks(at.height, 1);
    if (!block) {
      return block.error();
    }
    // Rewound since (another block there now): a later read concludes from the chain as it is.
    if (!block.value().empty() && block.value().front().hash == at.hash) {
      out.settle.insert(out.settle.end(), concluded.settle.begin(), concluded.settle.end());
      out.withdrawn.insert(out.withdrawn.end(), concluded.withdrawn.begin(), concluded.withdrawn.end());
      out.ended.insert(out.ended.end(), concluded.ended.begin(), concluded.ended.end());
    }
    held_.pop_front();
  }
  return out;
}

} // namespace pp::bank::chain
