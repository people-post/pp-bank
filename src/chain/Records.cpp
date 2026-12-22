#include "bank/chain/Records.h"

#include "ledger/chain/RecordHandler.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/common/Utilities.h"
#include "ledger/operation/Operation.h"

#include <algorithm>
#include <limits>

namespace pp::bank::chain {

namespace {

constexpr std::string_view RECORD_TAG = "pp-bank record v1";

void putU64(std::string& out, uint64_t value) {
  for (int shift = 56; shift >= 0; shift -= 8) {
    out.push_back(static_cast<char>((value >> shift) & 0xff));
  }
}

/** The least fee `call` may carry: the larger any config in force asks. */
Roe<uint64_t> feeFor(const RecordRules& rules, const ledger::operation::Operation& op, uint64_t program,
                     uint16_t method) {
  auto typed = op.record.decode();
  if (!typed) {
    return RoeErrorBase("the record does not decode: " + typed.error().message);
  }
  uint64_t fee = 0;
  for (const auto& config : rules.configs) {
    auto size = ledger::minimumFeeFor(config, typed.value());
    if (!size) {
      return RoeErrorBase("the record's fee: " + size.error().message);
    }
    const uint64_t cost = config.programs.costOf(program, method);
    if (cost > std::numeric_limits<uint64_t>::max() - size.value()) {
      return RoeErrorBase("the record's fee overflows");
    }
    fee = std::max(fee, size.value() + cost);
  }
  return fee;
}

} // namespace

uint64_t recordId(RecordKind kind, const std::vector<uint64_t>& object) {
  std::string input(RECORD_TAG);
  input.push_back(static_cast<char>(kind));
  for (const uint64_t n : object) {
    putU64(input, n);
  }
  const std::string hash = ledger::utl::sha256Raw(input);
  uint64_t id = 0;
  for (size_t i = 0; i < 8; ++i) {
    id = (id << 8) | static_cast<uint8_t>(hash[i]);
  }
  return id == 0 ? 1 : id;
}

Roe<RecordRules> recordRulesOf(const ProvenAccount& genesis) {
  if (!genesis.wallet) {
    return RoeErrorBase("no genesis account");
  }
  ledger::GenesisAccountMeta meta;
  if (!meta.ltsFromString(genesis.attachment)) {
    return RoeErrorBase("the genesis account's config does not read");
  }
  RecordRules rules;
  rules.networkId = meta.config.networkId;
  rules.configs.push_back(meta.config);
  uint64_t span = meta.config.maxValidationTimespanSeconds;
  if (meta.hasPending) {
    if (meta.pending.config.networkId != rules.networkId) {
      return RoeErrorBase("a pending config changes the network");
    }
    rules.configs.push_back(meta.pending.config);
    span = std::min(span, meta.pending.config.maxValidationTimespanSeconds);
  }
  // Past a minute's opening there must be room: a window the chain caps below it takes no record.
  if (span <= 60 || span > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
    return RoeErrorBase("the chain's window of " + std::to_string(span) + " s leaves no room for a record");
  }
  rules.windowSeconds = static_cast<int64_t>(span);
  return rules;
}

Roe<std::string> buildRecord(const RecordRules& rules, const std::string& genesisHash, const LedgerSigner& signer,
                             const CallRecord& call, int64_t nowS) {
  namespace op = ledger::operation;
  op::Common common;
  common.networkId = rules.networkId;
  common.genesisHash = genesisHash;
  common.signers.account = signer.account;
  common.signers.publicKeys = {signer.publicKey};
  common.window = op::windowFrom(nowS, rules.windowSeconds);
  common.idempotentId = recordId(call.kind, call.object);
  common.createdAt = nowS;

  // The size fee is on the arguments, not on the fee's own field: one build to price it, one to carry it.
  auto priced = op::programCall(common, call.account, call.program, call.method, call.args, 0, {}, 0);
  if (!priced) {
    return RoeErrorBase("the record: " + priced.error().message);
  }
  auto fee = feeFor(rules, priced.value(), call.program, call.method);
  if (!fee) {
    return fee.error();
  }
  auto built = op::programCall(common, call.account, call.program, call.method, call.args, 0, {}, fee.value());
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
  return ledger::utl::binaryPack(record.value());
}

} // namespace pp::bank::chain
