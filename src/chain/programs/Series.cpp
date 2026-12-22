#include "bank/chain/programs/Series.h"

#include "ledger/program/BuiltIn.h"
#include "ledger/program/Series.h"

namespace pp::bank::chain::programs {

namespace series = ledger::program::series;

CallRecord commitCall(uint64_t seriesId, const Commitment& c) {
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
  // Its effects (pp-ledger WIRE_SCHEMA, the series): the kept commitment in the ring and the state's head (next, final,
  // floor); the native deltas of the series and the signer; no nested call.
  call.effectsBytes = effectsBound({{{"ring", series::Kept::BYTES}, {"state", 8 + 1 + 8}}, {}});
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

} // namespace pp::bank::chain::programs
