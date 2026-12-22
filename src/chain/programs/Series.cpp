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
  return CallRecord{RecordKind::Commit, {seriesId, c.period}, seriesId, ledger::program::BuiltIn::SERIES,
                    series::M_COMMIT,   commit.encode()};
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
