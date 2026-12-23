#include "bank/chain/Closing.h"

#include "bank/chain/Proven.h"
#include "bank/chain/programs/Bond.h"
#include "bank/chain/programs/Vault.h"

#include "bank/engine/PeriodTree.h"

#include "ledger/ledger/AccountIds.h"
#include "ledger/program/Bond.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Bytes.h"
#include "ledger/program/Distribution.h"
#include "ledger/program/Series.h"
#include "ledger/program/Vault.h"

#include <algorithm>

namespace pp::bank::chain {

namespace bond = ledger::program::bond;
namespace distribution = ledger::program::distribution;
namespace series = ledger::program::series;
namespace vault = ledger::program::vault;
using engine::RecordKind;
using engine::SettledEffect;
using ledger::program::BuiltIn;

namespace {

/** The distribution program's shard level under `config`: its parameters', or a new network's default. */
Roe<uint8_t> shardDepthOf(const ledger::BlockChainConfig& config) {
  distribution::Params params;
  if (const std::string* bytes = config.programs.paramsOf(BuiltIn::DISTRIBUTION)) {
    auto set = distribution::Params::decode(*bytes);
    if (!set) {
      return RoeErrorBase("the chain's distribution parameters: " + set.error().message);
    }
    params = set.value();
  }
  return params.shardDepth();
}

} // namespace

std::vector<uint64_t> distributionIds(uint64_t vaultId, int64_t nowS, size_t count) {
  constexpr uint64_t FIRST = ledger::AccountIds::ID_FIRST_USER;
  constexpr uint64_t SPAN = ledger::AccountIds::ID_LIMIT - ledger::AccountIds::ID_FIRST_USER;
  std::vector<uint64_t> out;
  for (size_t i = 0; i < count; ++i) {
    ledger::program::Writer in;
    in.u64(vaultId).u64(static_cast<uint64_t>(nowS)).u32(static_cast<uint32_t>(i));
    const std::string h = ledger::program::taggedHash("pp-bank/distribution-id/v1", in.take());
    uint64_t v = 0;
    for (size_t b = 0; b < 8; ++b) {
      v = (v << 8) | static_cast<uint8_t>(h[b]);
    }
    out.push_back(FIRST + v % SPAN);
  }
  return out;
}

Closing::Closing(ChainView& chain, uint64_t series, LedgerSigner signer, std::string genesisHash)
    : chain_(chain), series_(series), signer_(std::move(signer)), genesisHash_(std::move(genesisHash)) {}

ClosingPlan Closing::plan(const engine::Book& book) {
  ClosingPlan out;
  out.last = book.closing();
  if (out.last) {
    out.final = book.closedPeriod(*out.last);
    out.payoutsOwed = book.owedPayouts().size() + book.returnsOwed().size();
  }
  for (const auto& [id, record] : book.pendingRecords()) {
    if (record.kind == RecordKind::Close) {
      out.close = record;
    } else if (record.kind == RecordKind::Release) {
      out.release = record;
    } else if (record.kind == RecordKind::Refund) {
      if (const auto number = engine::numberOf(record.object)) {
        out.refunds.emplace(*number, record);
      }
    }
  }
  return out;
}

Roe<ClosingRead> Closing::read(const ClosingPlan& plan, int64_t nowS) {
  ClosingRead out;
  if (!plan.last) {
    return out;
  }
  auto chainConfig = chain_.config();
  if (!chainConfig) {
    return chainConfig.error();
  }
  auto rules = recordRulesOf(chainConfig.value());
  if (!rules) {
    return RoeErrorBase("the chain's config: " + rules.error().message);
  }
  auto s = programAt(chain_, series_, BuiltIn::SERIES, "series");
  if (!s) {
    return s.error();
  }
  auto seriesTerms = series::Terms::decode(s.value().second.terms);
  if (!seriesTerms) {
    return RoeErrorBase("series " + std::to_string(series_) + ": " + seriesTerms.error().message);
  }
  auto seriesState = series::State::read(seriesTerms.value(), s.value().second);
  if (!seriesState) {
    return RoeErrorBase("series " + std::to_string(series_) + ": " + seriesState.error().message);
  }
  const uint64_t vaultId = seriesTerms.value().vault;
  const uint64_t bondId = seriesTerms.value().bond;
  auto v = programAt(chain_, vaultId, BuiltIn::VAULT, "vault");
  if (!v) {
    return v.error();
  }
  auto vaultTerms = vault::Terms::decode(v.value().second.terms);
  auto vaultState = vault::State::read(v.value().second);
  if (!vaultTerms || !vaultState) {
    return RoeErrorBase("vault " + std::to_string(vaultId) + ": " +
                        (!vaultTerms ? vaultTerms.error().message : vaultState.error().message));
  }
  auto b = programAt(chain_, bondId, BuiltIn::BOND, "bond");
  if (!b) {
    return b.error();
  }
  auto bondTerms = bond::Terms::decode(b.value().second.terms);
  auto bondState = bond::State::read(b.value().second);
  if (!bondTerms || !bondState) {
    return RoeErrorBase("bond " + std::to_string(bondId) + ": " +
                        (!bondTerms ? bondTerms.error().message : bondState.error().message));
  }
  const vault::Terms& vt = vaultTerms.value();
  const vault::State& vs = vaultState.value();
  const bond::Terms& bt = bondTerms.value();
  const bond::State& bs = bondState.value();
  const series::State& ss = seriesState.value();

  // The newest block of the three, and the earliest slot: what is due at it is due at any later landing.
  uint64_t slot = s.value().first.slot;
  for (const ProvenAccount* proven : {&s.value().first, &v.value().first, &b.value().first}) {
    if (proven->block >= out.at.height) {
      out.at = ReadAt{proven->block, proven->blockHash};
    }
    slot = std::min(slot, proven->slot);
  }
  const auto& front = rules.value().configs.front();
  const int64_t blockStartS = front.genesisTime + static_cast<int64_t>(slot * front.slotDuration);
  const auto settle = [&](const engine::RecordEffect& record, bool done) {
    if (done) {
      out.settle.push_back(Settle{record.id, SettledEffect::Outcome::Included, out.at.height});
    } else if (blockStartS > record.untilSec) {
      out.settle.push_back(Settle{record.id, SettledEffect::Outcome::Dead, 0});
    }
  };
  // A close, release or refund made by anyone settles the bank's: the vault and the bond show it, not who sent it.
  const bool vaultOpen = vs.phase == vault::Phase::Open;
  if (plan.close) {
    settle(*plan.close, !vaultOpen);
  }
  if (plan.release) {
    settle(*plan.release, bs.status == bond::Status::Released);
  }
  const uint64_t firstDeposit = vs.deposits > vt.depositsKept ? vs.deposits - vt.depositsKept : 0;
  std::map<uint64_t, vault::Deposit> refundable;
  if (!vaultOpen) {
    for (uint64_t n = std::max(vs.refundFrom, firstDeposit); n < vs.deposits; ++n) {
      auto d = vault::depositAt(v.value().second, vt, vs, n);
      if (!d) {
        return RoeErrorBase("vault " + std::to_string(vaultId) + "'s deposit " + std::to_string(n) + ": " +
                            d.error().message);
      }
      if (d.value().left > d.value().returning) {
        refundable.emplace(n, d.value());
      }
    }
  }
  for (const auto& [number, record] : plan.refunds) {
    settle(record, !vaultOpen && refundable.count(number) == 0);
  }

  if (!ss.ended || ss.kept.empty()) {
    out.waits = "period " + std::to_string(*plan.last) + "'s commitment, the final one, is not in a block yet";
    return out;
  }
  const series::Kept& final = ss.kept.back();
  if (final.period != *plan.last) {
    out.stop = "the series ended with period " + std::to_string(final.period) + ", but the bank closes with period " +
               std::to_string(*plan.last);
    out.everyPiece = true;
    return out;
  }
  const auto built = [&](const CallRecord& call) -> Roe<void> {
    auto record = buildRecord(rules.value(), genesisHash_, signer_, call, nowS);
    if (!record) {
      return record.error();
    }
    out.built.push_back(BuiltClosing{call.kind, call.object, std::move(record.value())});
    return {};
  };

  if (vaultOpen) {
    const uint64_t wait = std::max(bt.releaseDelaySlots, bt.checkWindowSlots + 1);
    if (plan.close) {
      out.waits = "the vault's close is sent";
    } else if (slot < final.slot || slot - final.slot < wait) {
      out.waits = "the vault closes from slot " + std::to_string(final.slot + wait);
    } else if (bs.openChallenges > 0) {
      out.waits = "the vault closes once the bond's " + std::to_string(bs.openChallenges) + " challenge(s) end";
    } else if (plan.payoutsOwed > 0) {
      // A withdrawal debited in the final tree, or a counted deposit's return, that the vault doesn't hold yet (the
      // link stopped across the wait, say): after the close the vault takes neither, and the customer would be out of
      // it for good. Payouts sends them; the close follows.
      out.waits = "the vault closes once it holds the " + std::to_string(plan.payoutsOwed) + " payout(s) the book owes";
    } else {
      std::optional<uint8_t> shardDepth;
      for (const auto& config : rules.value().configs) {
        auto depth = shardDepthOf(config);
        if (!depth) {
          return depth.error();
        }
        if (shardDepth && *shardDepth != depth.value()) {
          out.waits = "the vault closes once the chain's configs agree on the distributions' shard level";
          return out;
        }
        shardDepth = depth.value();
      }
      if (!plan.final) {
        out.stop = "period " + std::to_string(final.period) + ", the final one, is not in the book";
        return out;
      }
      auto tree = engine::periodTree(*plan.final);
      if (!tree) {
        out.stop = "period " + std::to_string(final.period) + "'s tree: " + tree.error().message;
        return out;
      }
      const ledger::program::Tree& t = tree.value();
      if (t.root().hash != final.root || t.root().sum != final.total || t.depth() != final.depth) {
        out.stop = "period " + std::to_string(final.period) + "'s tree is not the final commitment the series keeps";
        out.everyPiece = true;
        return out;
      }
      programs::VaultClose close;
      close.root = t.root();
      close.depth = t.depth();
      close.shardDepth = *shardDepth;
      if (t.depth() > *shardDepth) {
        close.shards = t.level(*shardDepth);
      }
      // The payouts it cancels: owed, of a later period than the final commitment's.
      const uint64_t firstPayout = vs.payouts > vt.payoutsKept ? vs.payouts - vt.payoutsKept : 0;
      for (uint64_t n = firstPayout; n < vs.payouts; ++n) {
        auto p = vault::payoutAt(v.value().second, vt, vs, n);
        if (p && p.value().status == vault::PayoutStatus::Owed && p.value().period > final.period) {
          ++close.cancels;
          close.returns += p.value().deposit > 0 ? 1 : 0;
        }
      }
      close.ids = distributionIds(vaultId, nowS, programs::distributionsOf(close).size());
      if (auto made = built(programs::closeCall(vaultId, close)); !made) {
        // Its shard nodes, created records and named ids past what one record may carry: the network's config
        // decides that, so it is a stop.
        out.stop = refusedStop("the vault's close", made.error());
        if (!out.stop.empty()) {
          return out;
        }
        return RoeErrorBase("the vault's close: " + made.error().message);
      }
      out.waits = "the vault's close is sent";
    }
    return out;
  }

  // Drained or closed: what the final commitment doesn't count back to its senders, then the bond released.
  size_t refunds = 0;
  for (const auto& [number, deposit] : refundable) {
    if (plan.refunds.count(number) != 0 || refunds == REFUNDS_A_READ) {
      continue;
    }
    if (auto made = built(programs::refundCall(vaultId, number)); !made) {
      const std::string which = "deposit " + std::to_string(number) + "'s refund";
      out.stop = refusedStop(which, made.error());
      if (!out.stop.empty()) {
        return out;
      }
      return RoeErrorBase(which + ": " + made.error().message);
    }
    ++refunds;
  }
  if (bs.status == bond::Status::Released) {
    out.closed = true;
    out.waits = "the bank is closed: its vault closed and its bond released";
  } else if (bs.status != bond::Status::Open) {
    out.waits = "the bond was slashed: nothing is released";
  } else if (plan.release) {
    out.waits = "the bond's release is sent";
  } else if (slot < final.slot || slot - final.slot < bt.releaseDelaySlots) {
    out.waits = "the bond is released from slot " + std::to_string(final.slot + bt.releaseDelaySlots);
  } else if (bs.openChallenges > 0) {
    out.waits = "the bond is released once its " + std::to_string(bs.openChallenges) + " challenge(s) end";
  } else {
    if (auto made = built(programs::releaseCall(bondId)); !made) {
      return RoeErrorBase("the bond's release: " + made.error().message);
    }
    out.waits = "the bond's release is sent";
  }
  return out;
}

Roe<std::vector<engine::RecordEffect>> Closing::apply(engine::Bank& bank, const ClosingRead& read) {
  for (const Settle& s : read.settle) {
    if (bank.book().pendingRecords().count(s.id) == 0) {
      continue; // settled by an earlier read
    }
    if (auto settled = bank.recordSettled(s.id, s.outcome, s.height); !settled) {
      return RoeErrorBase("record " + std::to_string(s.id) + ": " + settled.error().message);
    }
  }
  for (const BuiltClosing& b : read.built) {
    if (auto journaled = bank.recordBuilt(b.kind, b.object, b.record.bytes, b.record.untilSec); !journaled) {
      return RoeErrorBase("record " + std::to_string(b.record.id) + ": " + journaled.error().message);
    }
  }
  const ClosingPlan now = plan(bank.book());
  std::vector<engine::RecordEffect> toSend;
  for (const auto* record : {now.close ? &*now.close : nullptr, now.release ? &*now.release : nullptr}) {
    if (record != nullptr) {
      toSend.push_back(*record);
    }
  }
  for (const auto& [number, record] : now.refunds) {
    toSend.push_back(record);
  }
  return toSend;
}

std::vector<SendResult> Closing::send(const std::vector<engine::RecordEffect>& records) {
  std::vector<SendResult> out;
  for (const engine::RecordEffect& record : records) {
    out.push_back(chain_.send(record.bytes));
  }
  return out;
}

} // namespace pp::bank::chain
