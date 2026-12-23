#include "bank/chain/Payouts.h"

#include "bank/chain/Proven.h"
#include "bank/chain/programs/Vault.h"

#include "ledger/program/Bond.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Series.h"
#include "ledger/program/Statement.h"
#include "ledger/program/Vault.h"

#include <algorithm>
#include <optional>

namespace pp::bank::chain {

namespace series = ledger::program::series;
namespace vault = ledger::program::vault;
namespace bond = ledger::program::bond;
using engine::RecordKind;
using engine::SettledEffect;
using ledger::program::BuiltIn;

namespace {

/** What `pay` checks of a payout's time while the vault is open (pp-ledger's vault, PG047 (7)). */
struct PayRule {
  series::Terms terms;
  series::State state;
  bond::Status bondStatus{bond::Status::Open};
  uint64_t checkWindowSlots{0};
  std::optional<uint64_t> lowestTimely;
  uint64_t slot{0};

  bool payable(const vault::Payout& p) const {
    if (bondStatus != bond::Status::Open) {
      return false;
    }
    const series::Standing standing = series::standing(terms, state, slot);
    if (standing != series::Standing::Current && standing != series::Standing::Closed) {
      return false;
    }
    if (p.period >= state.next || state.kept.empty()) {
      return false;
    }
    // One the ring dropped was made before the ring's oldest, and by its own grace's end.
    uint64_t made = state.kept.front().slot;
    const auto kept =
        std::find_if(state.kept.begin(), state.kept.end(), [&](const series::Kept& k) { return k.period == p.period; });
    if (kept != state.kept.end()) {
      made = kept->slot;
    } else if (const auto graceEnd = terms.graceEndOf(p.period)) {
      made = std::min(made, *graceEnd);
    }
    if (slot <= made + checkWindowSlots) {
      return false;
    }
    return !(lowestTimely && *lowestTimely <= p.period);
  }
};

} // namespace

Payouts::Payouts(ChainView& chain, uint64_t vaultId, LedgerSigner signer, std::string genesisHash)
    : chain_(chain), vault_(vaultId), signer_(std::move(signer)), genesisHash_(std::move(genesisHash)) {}

PayoutsPlan Payouts::plan(const engine::Book& book) {
  PayoutsPlan out;
  out.owed = book.owedPayouts();
  for (const auto& [id, record] : book.pendingRecords()) {
    if (record.kind == RecordKind::Payout) {
      out.withdrawing.emplace(record.object, record);
    } else if (record.kind == RecordKind::Pay) {
      if (const auto number = engine::numberOf(record.object)) {
        out.paying.emplace(*number, record);
      }
    }
  }
  return out;
}

Roe<PayoutsRead> Payouts::read(const PayoutsPlan& plan, int64_t nowS) {
  PayoutsRead out;
  auto chainConfig = chain_.config();
  if (!chainConfig) {
    return chainConfig.error();
  }
  auto rules = recordRulesOf(chainConfig.value());
  if (!rules) {
    return RoeErrorBase("the chain's config: " + rules.error().message);
  }
  auto v = programAt(chain_, vault_, BuiltIn::VAULT, "vault");
  if (!v) {
    return v.error();
  }
  const auto& [provenVault, account] = v.value();
  const std::string what = "vault " + std::to_string(vault_);
  out.at = ReadAt{provenVault.block, provenVault.blockHash};
  auto terms = vault::Terms::decode(account.terms);
  auto state = vault::State::read(account);
  if (!terms || !state) {
    return RoeErrorBase(what + ": " + (!terms ? terms.error().message : state.error().message));
  }
  const vault::Terms& t = terms.value();
  const vault::State& st = state.value();
  const auto& config = rules.value().configs.front();
  // When the proven block's slot starts: a record whose window ended before it can no longer be in a block.
  const int64_t blockStartS = config.genesisTime + static_cast<int64_t>(provenVault.slot * config.slotDuration);

  // The payouts the vault still keeps: the withdrawals by their debit, and those owed.
  std::map<std::string, uint64_t> byDebit;
  std::map<uint64_t, vault::Payout> kept;
  const uint64_t first = st.payouts > t.payoutsKept ? st.payouts - t.payoutsKept : 0;
  for (uint64_t n = first; n < st.payouts; ++n) {
    auto p = vault::payoutAt(account, t, st, n);
    if (!p) {
      return RoeErrorBase(what + "'s payout " + std::to_string(n) + ": " + p.error().message);
    }
    if (p.value().deposit == 0) {
      byDebit.emplace(p.value().debit, n);
    }
    kept.emplace(n, std::move(p.value()));
  }

  // What `withdraw` and `pay` check of the series and the bond, while the vault is open.
  PayRule rule;
  rule.slot = provenVault.slot;
  if (st.phase == vault::Phase::Open) {
    auto s = programAt(chain_, t.series, BuiltIn::SERIES, "series");
    if (!s) {
      return s.error();
    }
    auto seriesTerms = series::Terms::decode(s.value().second.terms);
    if (!seriesTerms) {
      return RoeErrorBase("series " + std::to_string(t.series) + ": " + seriesTerms.error().message);
    }
    auto seriesState = series::State::read(seriesTerms.value(), s.value().second);
    if (!seriesState) {
      return RoeErrorBase("series " + std::to_string(t.series) + ": " + seriesState.error().message);
    }
    auto b = programAt(chain_, t.bond, BuiltIn::BOND, "bond");
    if (!b) {
      return b.error();
    }
    auto bondTerms = bond::Terms::decode(b.value().second.terms);
    auto bondState = bond::State::read(b.value().second);
    if (!bondTerms || !bondState) {
      return RoeErrorBase("bond " + std::to_string(t.bond) + ": " +
                          (!bondTerms ? bondTerms.error().message : bondState.error().message));
    }
    auto timely = bond::Timely::read(b.value().second, bondTerms.value().timelyPeriods);
    if (!timely) {
      return RoeErrorBase("bond " + std::to_string(t.bond) + ": " + timely.error().message);
    }
    rule.terms = seriesTerms.value();
    rule.state = std::move(seriesState.value());
    rule.bondStatus = bondState.value().status;
    rule.checkWindowSlots = bondTerms.value().checkWindowSlots;
    rule.lowestTimely = timely.value().lowest();
  }

  // 1 and 2: the withdrawals.
  for (const engine::OwedPayout& owed : plan.owed) {
    const std::string which = "withdrawal " + std::to_string(owed.seq);
    if (owed.authorization.empty()) {
      out.stop = which + " has no authorization journaled: it was made before the bank kept them";
      return out;
    }
    auto debit = programs::debitOf(owed);
    if (!debit) {
      return debit.error();
    }
    const auto held = byDebit.find(debit.value());
    const auto pending = plan.withdrawing.find(debit.value());
    if (held != byDebit.end()) {
      out.withdrawn.push_back(Withdrawn{owed.seq, held->second});
      if (pending != plan.withdrawing.end()) {
        out.settle.push_back(Settle{pending->second.id, SettledEffect::Outcome::Included, provenVault.block});
      }
      continue;
    }
    if (pending != plan.withdrawing.end()) {
      if (blockStartS > pending->second.untilSec) {
        out.settle.push_back(Settle{pending->second.id, SettledEffect::Outcome::Dead, 0});
      }
      continue;
    }
    if (st.phase != vault::Phase::Open) {
      out.waits = which + " waits: the vault was drained or closed";
      continue;
    }
    // The vault takes a withdrawal only while its bond is open (its `readLive`).
    if (rule.bondStatus != bond::Status::Open) {
      out.waits = which + " waits: the bond is not open";
      continue;
    }
    auto statement = ledger::program::Statement::decode(owed.statement);
    if (!statement) {
      return RoeErrorBase(which + "'s statement: " + statement.error().message);
    }
    const uint64_t sequence = statement.value().sequence;
    const auto& ss = rule.state;
    // As the vault finds the commitment a statement falls in: a dropped one can no longer prove it.
    if (!ss.kept.empty() && ss.kept.front().period > 0 && sequence <= ss.floor) {
      out.stop = which + "'s period left the series' ring before the vault held it";
      return out;
    }
    const bool covered =
        std::any_of(ss.kept.begin(), ss.kept.end(), [&](const series::Kept& k) { return k.lastSequence >= sequence; });
    if (!covered) {
      out.waits = which + " waits for its period's commitment";
      continue;
    }
    auto call = programs::withdrawCall(vault_, owed);
    if (!call) {
      return call.error();
    }
    auto built = buildRecord(rules.value(), genesisHash_, signer_, call.value(), nowS);
    if (!built) {
      out.stop = refusedStop(which, built.error());
      if (!out.stop.empty()) {
        return out;
      }
      return RoeErrorBase(which + ": " + built.error().message);
    }
    out.built.push_back(BuiltPayoutRecord{RecordKind::Payout, call.value().object, std::move(built.value())});
  }

  // 3: the payments, of every payout the vault owes, once it would pay it.
  for (const auto& [number, record] : plan.paying) {
    const auto p = kept.find(number);
    if (p == kept.end() || p->second.status != vault::PayoutStatus::Owed) {
      out.settle.push_back(Settle{record.id, SettledEffect::Outcome::Included, provenVault.block});
    } else if (blockStartS > record.untilSec) {
      out.settle.push_back(Settle{record.id, SettledEffect::Outcome::Dead, 0});
    }
  }
  uint64_t holds = account.held;
  for (const auto& [number, p] : kept) {
    if (p.status != vault::PayoutStatus::Owed || plan.paying.count(number) != 0) {
      continue;
    }
    // After a drain or a close every window has passed: what is still owed is payable (PG047 (4)).
    if (st.phase == vault::Phase::Open && !rule.payable(p)) {
      continue;
    }
    // What `pay` would refuse at run time, leaving the payout owed: checked first, so no record dies of it.
    const std::string which = "payout " + std::to_string(number);
    if (holds < p.amount) {
      out.waits =
          which + " waits: the vault holds " + std::to_string(holds) + ", less than its " + std::to_string(p.amount);
      continue;
    }
    auto destination = chain_.account(p.destination);
    if (!destination) {
      return destination.error();
    }
    if (!destination.value().wallet) {
      out.waits = which + " waits: its destination " + std::to_string(p.destination) +
                  " is not on the ledger, until its owner redirects it";
      continue;
    }
    // Any other refusal: a few records, then the operator (a restart tries again).
    if (payBuilt_[number] >= MAX_PAYS_UNPAID) {
      out.waits =
          which + ": " + std::to_string(MAX_PAYS_UNPAID) + " records went unpaid; the operator looks, then restarts";
      continue;
    }
    ++payBuilt_[number];
    holds -= p.amount;
    auto built = buildRecord(rules.value(), genesisHash_, signer_, programs::payCall(vault_, number), nowS);
    if (!built) {
      out.stop = refusedStop(which, built.error());
      if (!out.stop.empty()) {
        return out;
      }
      return RoeErrorBase(which + ": " + built.error().message);
    }
    out.built.push_back(BuiltPayoutRecord{RecordKind::Pay, engine::objectOf(number), std::move(built.value())});
  }
  return out;
}

Roe<std::vector<engine::RecordEffect>> Payouts::apply(engine::Bank& bank, const PayoutsRead& read) {
  if (!read.stop.empty()) {
    return std::vector<engine::RecordEffect>();
  }
  for (const Settle& s : read.settle) {
    if (bank.book().pendingRecords().count(s.id) == 0) {
      continue; // settled by an earlier read
    }
    if (auto settled = bank.recordSettled(s.id, s.outcome, s.height); !settled) {
      return RoeErrorBase("record " + std::to_string(s.id) + ": " + settled.error().message);
    }
  }
  for (const Withdrawn& w : read.withdrawn) {
    const auto& owed = bank.book().owedPayouts();
    if (std::none_of(owed.begin(), owed.end(), [&](const engine::OwedPayout& o) { return o.seq == w.seq; })) {
      continue; // marked by an earlier read
    }
    if (auto held = bank.withdrawn(w.seq, w.payout); !held) {
      return RoeErrorBase("withdrawal " + std::to_string(w.seq) + ": " + held.error().message);
    }
  }
  for (const BuiltPayoutRecord& b : read.built) {
    if (auto journaled = bank.recordBuilt(b.kind, b.object, b.record.bytes, b.record.untilSec); !journaled) {
      return RoeErrorBase("a payout's record: " + journaled.error().message);
    }
  }
  std::vector<engine::RecordEffect> toSend;
  for (const auto& [id, record] : bank.book().pendingRecords()) {
    if (record.kind == RecordKind::Payout || record.kind == RecordKind::Pay) {
      toSend.push_back(record);
    }
  }
  return toSend;
}

std::vector<SendResult> Payouts::send(const std::vector<engine::RecordEffect>& records) {
  std::vector<SendResult> out;
  for (const engine::RecordEffect& record : records) {
    out.push_back(chain_.send(record.bytes));
  }
  return out;
}

} // namespace pp::bank::chain
