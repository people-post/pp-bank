#include "bank/chain/programs/Series.h"

#include "ledger/chain/Types.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Series.h"

namespace pp::bank::chain::programs {

namespace series = ledger::program::series;

CallRecord commitCall(uint64_t seriesId, const Commitment& c, uint64_t pay) {
  series::Commit commit;
  commit.period = c.period;
  commit.root = c.root;
  commit.total = c.total;
  commit.depth = c.depth;
  commit.lastSequence = c.lastSequence;
  commit.final = c.final;
  commit.deposits = c.deposits;
  CallRecord call;
  call.kind = engine::RecordKind::Commit;
  call.object = engine::objectOf(c.period);
  call.account = seriesId;
  call.program = ledger::program::BuiltIn::SERIES;
  call.method = series::M_COMMIT;
  call.args = commit.encode();
  call.amount = pay;
  // Its effects (pp-ledger WIRE_SCHEMA, the series): the kept commitment in the ring and the state's head (next, final,
  // floor). A late one paying its fee touches three accounts: the amount to the series, the fee from it to the fee
  // account, the rest back to the signer; and a fourth as a margin. No nested call.
  call.effectsBytes = effectsBound({{{"ring", series::Kept::BYTES}, {"state", 8 + 1 + 8}}, {}, {}, {}});
  call.frames = {{ledger::program::BuiltIn::SERIES, series::M_COMMIT}};
  return call;
}

Roe<Commitment> commitmentOf(const std::string& args) {
  auto commit = series::Commit::decode(args);
  if (!commit) {
    return RoeErrorBase("not a commitment: " + commit.error().message);
  }
  const auto& c = commit.value();
  return Commitment{c.period, c.root, c.total, c.depth, c.lastSequence, c.final, c.deposits};
}

Roe<Commitment> commitmentIn(const std::string& record) {
  auto unpacked = ledger::utl::binaryUnpack<ledger::Ledger::Record>(record);
  if (!unpacked) {
    return RoeErrorBase("not a record: " + unpacked.error().message);
  }
  auto typed = unpacked.value().decode();
  if (!typed) {
    return RoeErrorBase("not a record: " + typed.error().message);
  }
  const auto* call = std::get_if<ledger::Ledger::TxProgramCall>(&typed.value());
  if (call == nullptr || call->method != series::M_COMMIT) {
    return RoeErrorBase("not a commit call");
  }
  return commitmentOf(call->meta);
}

} // namespace pp::bank::chain::programs
