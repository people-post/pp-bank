#include "bank/chain/Anchor.h"

#include "bank/chain/Proven.h"

#include "bank/engine/PeriodTree.h"

#include "ledger/chain/TxFees.h"
#include "ledger/program/Bond.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Distribution.h"
#include "ledger/program/Tree.h"
#include "ledger/program/Vault.h"

#include <algorithm>

namespace pp::bank::chain {

namespace series = ledger::program::series;
namespace vault = ledger::program::vault;
namespace bond = ledger::program::bond;
namespace distribution = ledger::program::distribution;
using engine::RecordKind;
using engine::SettledEffect;
using ledger::program::BuiltIn;

namespace {

/**
 * Why the series' `commit` of `read.state.next` would be refused for rent (pp-ledger Series.cpp, PG046): the series,
 * its bond and its vault each pay their rent from the proven slot through the series' windows, under every config in
 * force. Checked at the proven slot, which asks at least what any later landing slot does. A final commitment's bound
 * is its own slot plus the bond's release delay and check window (PG047 (5)): checked at the latest it can land, its
 * record's window past the proven slot. Empty when they can.
 */
std::string rentShortOf(const AnchorRead& read, bool final, uint64_t releaseDelaySlots, uint64_t checkWindowSlots,
                        const std::pair<ProvenAccount, ledger::ProgramAccount>& seriesRead,
                        const std::pair<ProvenAccount, ledger::ProgramAccount>& bondRead,
                        const std::optional<std::pair<ProvenAccount, ledger::ProgramAccount>>& vaultRead) {
  for (const auto& config : read.rules.configs) {
    const ledger::program::Network network = networkOf(config);
    const uint64_t slotSeconds = std::max<uint64_t>(config.slotDuration, 1);
    const uint64_t landing =
        read.slot +
        (static_cast<uint64_t>(std::max<int64_t>(read.rules.windowSeconds, 0)) + slotSeconds - 1) / slotSeconds;
    const auto until = final ? std::optional<uint64_t>(landing + releaseDelaySlots + checkWindowSlots)
                             : series::livesThrough(read.terms, read.state.next + 1, checkWindowSlots, network);
    if (!until) {
      return "the series' windows run past any slot";
    }
    const auto rentOf = [&config](const ledger::program::NewAccount& asked) -> ledger::program::Roe<uint64_t> {
      ledger::ProgramAccount made;
      made.program = asked.program;
      made.terms = asked.terms;
      made.onEnd = asked.onEnd;
      made.capacity = asked.capacity;
      made.held = asked.held;
      auto rent = ledger::chain_tx::programRentFee(config, made);
      if (!rent) {
        return ledger::program::Error(rent.error().message);
      }
      return rent.value();
    };
    const auto check = [&](std::string_view who, const std::pair<ProvenAccount, ledger::ProgramAccount>& account) {
      return series::checkAccountRentThrough(who, viewOf(account.first, account.second), *until, read.slot, rentOf,
                                             network);
    };
    if (auto paid = check("The series", seriesRead); !paid) {
      return paid.error().message;
    }
    if (auto paid = check("The bond", bondRead); !paid) {
      return paid.error().message;
    }
    if (vaultRead) {
      if (auto paid = check("The vault", *vaultRead); !paid) {
        return paid.error().message;
      }
    }
  }
  return {};
}

} // namespace

Anchor::Anchor(ChainView& chain, uint64_t seriesId, LedgerSigner signer, std::string genesisHash)
    : chain_(chain), series_(seriesId), signer_(std::move(signer)), genesisHash_(std::move(genesisHash)) {}

Roe<AnchorRead> Anchor::read() {
  AnchorRead out;
  auto status = chain_.status();
  if (!status) {
    return status.error();
  }
  out.finalized = status.value().finalized;
  auto chainConfig = chain_.config();
  if (!chainConfig) {
    return chainConfig.error();
  }
  auto rules = recordRulesOf(chainConfig.value());
  if (!rules) {
    return RoeErrorBase("the chain's config: " + rules.error().message);
  }
  auto finality = finalityOf(chainConfig.value());
  if (!finality) {
    return RoeErrorBase("the chain's config: " + finality.error().message);
  }
  out.rules = std::move(rules.value());
  out.deepest = distribution::Params{}.maxTreeDepth();
  for (const auto& config : out.rules.configs) {
    distribution::Params shard;
    if (const std::string* bytes = config.programs.paramsOf(BuiltIn::DISTRIBUTION)) {
      auto set = distribution::Params::decode(*bytes);
      if (!set) {
        return RoeErrorBase("the chain's distribution parameters: " + set.error().message);
      }
      shard = set.value();
    }
    out.deepest = std::min(out.deepest, shard.maxTreeDepth());
  }

  auto s = programAt(chain_, series_, BuiltIn::SERIES, "series");
  if (!s) {
    return s.error();
  }
  const auto& [provenSeries, seriesAccount] = s.value();
  auto terms = series::Terms::decode(seriesAccount.terms);
  if (!terms) {
    return RoeErrorBase("series " + std::to_string(series_) + ": " + terms.error().message);
  }
  auto state = series::State::read(terms.value(), seriesAccount);
  if (!state) {
    return RoeErrorBase("series " + std::to_string(series_) + ": " + state.error().message);
  }
  out.terms = terms.value();
  out.state = std::move(state.value());
  out.block = provenSeries.block;
  out.at = ReadAt{provenSeries.block, provenSeries.blockHash};
  out.slot = provenSeries.slot;
  const auto& config = out.rules.configs.front();
  out.blockStartS = config.genesisTime + static_cast<int64_t>(provenSeries.slot * config.slotDuration);

  std::optional<std::pair<ProvenAccount, ledger::ProgramAccount>> vaultRead;
  if (out.terms.vault != 0) {
    auto v = programAt(chain_, out.terms.vault, BuiltIn::VAULT, "vault");
    if (!v) {
      return v.error();
    }
    vaultRead = v.value();
    const ledger::ProgramAccount& account = v.value().second;
    auto vaultTerms = vault::Terms::decode(account.terms);
    auto vaultState = vault::State::read(account);
    if (!vaultTerms || !vaultState) {
      return RoeErrorBase("vault " + std::to_string(out.terms.vault) + ": " +
                          (!vaultTerms ? vaultTerms.error().message : vaultState.error().message));
    }
    out.vaultHeld = account.held;
    out.vaultOwed = vault::owed(account, vaultTerms.value(), vaultState.value());
    out.vaultDeposits = vaultState.value().deposits;
    const uint64_t counted = out.state.kept.empty() ? 0 : out.state.kept.back().deposits;
    auto due = vault::dueBefore(account, vaultTerms.value(), vaultState.value(), counted,
                                out.terms.startOf(out.state.next).value_or(0), finality.value().countSlots);
    if (!due) {
      return RoeErrorBase("vault " + std::to_string(out.terms.vault) + ": " + due.error().message);
    }
    out.depositsDue = due.value();
  }
  if (out.terms.bond != 0) {
    auto b = programAt(chain_, out.terms.bond, BuiltIn::BOND, "bond");
    if (!b) {
      return b.error();
    }
    auto bondState = bond::State::read(b.value().second);
    if (!bondState) {
      return RoeErrorBase("bond " + std::to_string(out.terms.bond) + ": " + bondState.error().message);
    }
    if (bondState.value().status != bond::Status::Open) {
      if (out.state.ended) {
        // After the final commitment the anchor has nothing more to do: the close releases the bond.
        return out;
      }
      out.stop = "bond " + std::to_string(out.terms.bond) +
                 " is not open before the series' final commitment: the series commits no more";
      return out;
    }
    out.bondHeld = b.value().second.held;
    auto bondTerms = bond::Terms::decode(b.value().second.terms);
    if (!bondTerms) {
      return RoeErrorBase("bond " + std::to_string(out.terms.bond) + ": " + bondTerms.error().message);
    }
    const auto& bt = bondTerms.value();
    out.rentShort = rentShortOf(out, false, bt.releaseDelaySlots, bt.checkWindowSlots, s.value(), b.value(), vaultRead);
    out.rentShortFinal =
        rentShortOf(out, true, bt.releaseDelaySlots, bt.checkWindowSlots, s.value(), b.value(), vaultRead);
  }
  return out;
}

AnchorPlan Anchor::plan(const engine::Book& book, const AnchorRead& read) {
  AnchorPlan out;
  if (!read.stop.empty()) {
    out.stop = read.stop;
    return out;
  }
  const series::Terms& bookTerms = book.periods().terms();
  if (bookTerms.startSlot != read.terms.startSlot || bookTerms.periodSlots != read.terms.periodSlots ||
      (bookTerms.kept != 0 && bookTerms.kept != read.terms.kept) ||
      (read.terms.vault != 0 && read.terms.vault != book.config().vault)) {
    out.stop = "the series' periods, kept commitments or vault are not the book's";
    return out;
  }

  // The pending commitments: in a block once the series moved past them, with the bank's root.
  bool sending = false;
  for (const auto& [id, record] : book.pendingRecords()) {
    if (record.kind != RecordKind::Commit) {
      continue;
    }
    const auto period = engine::numberOf(record.object);
    if (!period) {
      out.stop = "a commitment record of no period";
      return out;
    }
    if (read.state.next > *period) {
      const auto kept = std::find_if(read.state.kept.begin(), read.state.kept.end(),
                                     [&](const series::Kept& k) { return k.period == *period; });
      auto ours = programs::commitmentIn(record.bytes);
      if (kept == read.state.kept.end() || !ours) {
        out.stop = "period " + std::to_string(*period) + " was committed and can't be checked against the bank's";
        return out;
      }
      if (kept->root != ours.value().root) {
        // Only the bank's ledger key commits, and it journals every record before the first send (case 5).
        out.stop = "period " + std::to_string(*period) + " was committed with another root than the bank's";
        out.everyPiece = true;
        return out;
      }
      out.settle.push_back(Settle{id, SettledEffect::Outcome::Included, kept->height});
    } else if (read.blockStartS > record.untilSec) {
      // Built again once it is journaled dead, which waits for this read to be final.
      out.settle.push_back(Settle{id, SettledEffect::Outcome::Dead, 0});
      out.waits = "period " + std::to_string(*period) + "'s commitment is built again once its window's end is final";
      sending = true;
    } else {
      sending = true;
    }
  }
  if (sending || read.state.ended) {
    return out;
  }
  const uint64_t n = read.state.next;
  if (series::standing(read.terms, read.state, read.slot) == series::Standing::Missed) {
    out.stop = "period " + std::to_string(n) + " was missed: the series commits no more";
    return out;
  }
  auto closed = book.closedPeriod(n);
  if (!closed) {
    if (book.lastClosed() && *book.lastClosed() >= n) {
      out.stop = "period " + std::to_string(n) + " is due and its leaves are no longer kept";
    } else {
      out.waits = "period " + std::to_string(n) + " has not closed";
    }
    return out;
  }
  if (!closed->fault.empty()) {
    out.stop = "period " + std::to_string(n) + ": " + closed->fault;
    return out;
  }
  const uint64_t deposits = book.closedDeposits(n).value_or(0);
  // Its cover counts the vault less what it owes: a counted deposit's return is in it only once final.
  for (const engine::OwedReturn& owed : book.returnsOwed()) {
    if (owed.deposit < deposits) {
      out.waits = "deposit " + std::to_string(owed.deposit) + "'s return is not in a block";
      return out;
    }
  }
  for (const auto& [number, height] : book.returnsIncluded()) {
    if (number >= deposits) {
      break;
    }
    if (height > read.finalized) {
      out.waits = "deposit " + std::to_string(number) + "'s return is not final";
      return out;
    }
  }
  if (deposits < read.depositsDue || deposits > read.vaultDeposits) {
    out.stop = "period " + std::to_string(n) + " closed counting " + std::to_string(deposits) +
               " deposits; the vault has " + std::to_string(read.vaultDeposits) + " and asks " +
               std::to_string(read.depositsDue) + " at least";
    return out;
  }
  // The closing period's commitment is the series' last (DESIGN § 2, "Closing, step by step").
  out.final = book.closing() && *book.closing() == n;
  const std::string& rentShort = out.final ? read.rentShortFinal : read.rentShort;
  if (!rentShort.empty()) {
    // The series would refuse it: an alarm until the operator pays the rent in, then it goes as it is.
    out.waits = "period " + std::to_string(n) + "'s commitment waits for rent: " + rentShort;
    return out;
  }
  out.period = std::move(closed);
  out.deposits = deposits;
  return out;
}

Roe<AnchorBuilt> Anchor::build(const AnchorRead& read, const AnchorPlan& plan, int64_t nowS) const {
  AnchorBuilt out;
  if (!plan.period || !plan.stop.empty()) {
    return out;
  }
  const engine::ClosedPeriod& period = *plan.period;
  const std::string what = "period " + std::to_string(period.period);
  auto tree = engine::periodTree(period);
  if (!tree) {
    out.stop = what + "'s tree: " + tree.error().message;
    return out;
  }
  const ledger::program::Node& root = tree.value().root();
  if (read.terms.bond != 0 && tree.value().depth() > read.deepest) {
    out.stop = what + "'s tree is " + std::to_string(tree.value().depth()) + " deep: a settlement splits " +
               std::to_string(read.deepest) + " at most";
    return out;
  }
  const uint64_t cover = read.vaultHeld > read.vaultOwed ? read.vaultHeld - read.vaultOwed : 0;
  if (read.terms.vault != 0 && root.sum > cover) {
    out.stop = what + "'s total of " + std::to_string(root.sum) + " passes the " + std::to_string(cover) +
               " the vault holds for it";
    return out;
  }
  const programs::Commitment c{period.period,       root.hash,  root.sum,     tree.value().depth(),
                               period.lastSequence, plan.final, plan.deposits};
  auto built = buildRecord(read.rules, genesisHash_, signer_, programs::commitCall(series_, c), nowS);
  if (!built) {
    out.stop = refusedStop(what + "'s commitment", built.error());
    if (!out.stop.empty()) {
      return out;
    }
    return RoeErrorBase(what + "'s commitment: " + built.error().message);
  }
  // One whose window reaches past the deadline may land late: it pays the fee for the whole grace, the rest back.
  const auto& config = read.rules.configs.front();
  const auto deadline = read.terms.deadlineOf(period.period);
  if (read.terms.bond != 0 && deadline &&
      built.value().untilSec >= config.genesisTime + static_cast<int64_t>(*deadline * config.slotDuration)) {
    out.pay = series::lateFee(read.terms, read.bondHeld, read.terms.graceSlots, config.slotDuration);
    built = buildRecord(read.rules, genesisHash_, signer_, programs::commitCall(series_, c, out.pay), nowS);
    if (!built) {
      out.stop = refusedStop(what + "'s commitment", built.error());
      if (!out.stop.empty()) {
        return out;
      }
      return RoeErrorBase(what + "'s commitment: " + built.error().message);
    }
  }
  out.commitment = c;
  out.record = std::move(built.value());
  return out;
}

Roe<std::vector<engine::RecordEffect>> Anchor::apply(engine::Bank& bank, const AnchorPlan& plan,
                                                     const AnchorBuilt& built) {
  if (!plan.stop.empty() || !built.stop.empty()) {
    return std::vector<engine::RecordEffect>();
  }
  for (const Settle& s : plan.settle) {
    if (bank.book().pendingRecords().count(s.id) == 0) {
      continue; // settled by an earlier read
    }
    if (auto settled = bank.recordSettled(s.id, s.outcome, s.height); !settled) {
      return RoeErrorBase("record " + std::to_string(s.id) + ": " + settled.error().message);
    }
  }
  if (built.commitment) {
    auto journaled = bank.recordBuilt(RecordKind::Commit, engine::objectOf(built.commitment->period),
                                      built.record.bytes, built.record.untilSec);
    if (!journaled) {
      return RoeErrorBase("period " + std::to_string(built.commitment->period) +
                          "'s commitment: " + journaled.error().message);
    }
  }
  std::vector<engine::RecordEffect> toSend;
  for (const auto& [id, record] : bank.book().pendingRecords()) {
    if (record.kind == RecordKind::Commit) {
      toSend.push_back(record);
    }
  }
  return toSend;
}

std::vector<SendResult> Anchor::send(const std::vector<engine::RecordEffect>& records) {
  std::vector<SendResult> out;
  for (const engine::RecordEffect& record : records) {
    out.push_back(chain_.send(record.bytes));
  }
  return out;
}

} // namespace pp::bank::chain
