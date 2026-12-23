#include "bank/chain/Rent.h"

#include "bank/chain/Proven.h"

#include "ledger/chain/RecordHandler.h"
#include "ledger/chain/TxFees.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/ledger/AccountIds.h"
#include "ledger/operation/Operation.h"
#include "ledger/program/Bond.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Series.h"

#include <algorithm>
#include <limits>
#include <optional>

namespace pp::bank::chain {

namespace bond = ledger::program::bond;
namespace series = ledger::program::series;
using engine::RecordKind;
using engine::SettledEffect;
using ledger::program::BuiltIn;

namespace {

constexpr uint64_t WEEK_SECONDS = 7ULL * 24 * 3600;

uint64_t slotsOf(uint64_t seconds, uint64_t slotDuration) {
  const uint64_t d = std::max<uint64_t>(slotDuration, 1);
  return seconds / d + (seconds % d != 0 ? 1 : 0);
}

uint64_t nativeOf(const ProvenAccount& account) {
  if (!account.wallet) {
    return 0;
  }
  const auto it = account.wallet->mBalances.find(ledger::AccountIds::ID_GENESIS);
  return it == account.wallet->mBalances.end() || it->second < 0 ? 0 : static_cast<uint64_t>(it->second);
}

/** A transfer of `amount` to `to` by `signer` for `object`, its fee the larger any config asks. */
Roe<BuiltRecord> buildTransfer(const RecordRules& rules, const std::string& genesisHash, const LedgerSigner& signer,
                               const std::string& object, uint64_t to, uint64_t amount, int64_t nowS) {
  namespace op = ledger::operation;
  op::Common common;
  common.networkId = rules.networkId;
  common.genesisHash = genesisHash;
  common.signers.account = signer.account;
  common.signers.publicKeys = {signer.publicKey};
  common.window = op::windowFrom(nowS, rules.windowSeconds);
  common.idempotentId = engine::recordId(RecordKind::Rent, object);
  common.createdAt = nowS;
  auto priced = op::transfer(common, to, amount, 0);
  if (!priced) {
    return RoeErrorBase("the record: " + priced.error().message);
  }
  auto typed = priced.value().record.decode();
  if (!typed) {
    return RoeErrorBase("the record does not decode: " + typed.error().message);
  }
  uint64_t fee = 0;
  for (const auto& config : rules.configs) {
    auto least = ledger::minimumFeeFor(config, typed.value());
    if (!least) {
      return RoeErrorBase("the record's fee: " + least.error().message);
    }
    fee = std::max(fee, least.value());
  }
  auto built = op::transfer(common, to, amount, fee);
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

/**
 * The slot `balance` pays rent through at least from `slot`: whole renewals of `rent`, each at least
 * `max(renewalSeconds, slotDuration)` apart (as `series::rentThrough` counts them), capped at the last slot.
 */
uint64_t paidThroughOf(uint64_t balance, uint64_t rent, uint64_t slot, const ledger::program::Network& net) {
  constexpr uint64_t MOST = std::numeric_limits<uint64_t>::max();
  const uint64_t interval = std::max<uint64_t>(net.renewalSeconds, net.slotDuration);
  if (rent == 0 || net.slotDuration == 0) {
    return MOST;
  }
  const uint64_t renewals = balance / rent;
  const uint64_t perRenewal = interval / net.slotDuration; // whole slots a renewal lasts at least
  if (perRenewal != 0 && renewals > (MOST - slot) / perRenewal) {
    return MOST;
  }
  return slot + renewals * perRenewal;
}

/** One of the three as read. */
struct Held {
  uint64_t id{0};
  std::string what;
  ProvenAccount proven;
  ledger::ProgramAccount program;
};

} // namespace

std::string rentObject(uint64_t account, uint64_t through, uint64_t provenSlot) {
  return engine::objectOf(account) + engine::objectOf(through) + engine::objectOf(provenSlot);
}

std::optional<uint64_t> rentAccountOf(std::string_view object) {
  if (object.size() != 16 && object.size() != 24) {
    return std::nullopt;
  }
  return engine::numberOf(object.substr(0, 8));
}

Rent::Rent(ChainView& chain, uint64_t series, LedgerSigner signer, std::string genesisHash, uint64_t rentWeeks)
    : chain_(chain),
      series_(series),
      signer_(std::move(signer)),
      genesisHash_(std::move(genesisHash)),
      rentWeeks_(rentWeeks) {}

RentPlan Rent::plan(const engine::Book& book) {
  RentPlan out;
  for (const auto& [id, record] : book.pendingRecords()) {
    if (record.kind != RecordKind::Rent) {
      continue;
    }
    if (const auto account = rentAccountOf(record.object)) {
      out.pending.emplace(*account, record);
    }
  }
  return out;
}

Roe<RentRead> Rent::read(const RentPlan& plan, int64_t nowS) {
  RentRead out;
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
  auto terms = series::Terms::decode(s.value().second.terms);
  if (!terms) {
    return RoeErrorBase("series " + std::to_string(series_) + ": " + terms.error().message);
  }
  auto state = series::State::read(terms.value(), s.value().second);
  if (!state) {
    return RoeErrorBase("series " + std::to_string(series_) + ": " + state.error().message);
  }
  std::vector<Held> held{Held{series_, "the series", s.value().first, s.value().second}};
  uint64_t checkWindow = 0;
  if (terms.value().bond != 0) {
    auto b = programAt(chain_, terms.value().bond, BuiltIn::BOND, "bond");
    if (!b) {
      return b.error();
    }
    auto bt = bond::Terms::decode(b.value().second.terms);
    if (!bt) {
      return RoeErrorBase("bond " + std::to_string(terms.value().bond) + ": " + bt.error().message);
    }
    checkWindow = bt.value().checkWindowSlots;
    held.push_back(Held{terms.value().bond, "the bond", b.value().first, b.value().second});
  }
  if (terms.value().vault != 0) {
    auto v = programAt(chain_, terms.value().vault, BuiltIn::VAULT, "vault");
    if (!v) {
      return v.error();
    }
    held.push_back(Held{terms.value().vault, "the vault", v.value().first, v.value().second});
  }
  auto ledgerAccount = chain_.account(signer_.account);
  if (!ledgerAccount) {
    return ledgerAccount.error();
  }
  out.ledgerBalance = nativeOf(ledgerAccount.value());
  for (const Held& h : held) {
    if (h.proven.block >= out.at.height) {
      out.at = ReadAt{h.proven.block, h.proven.blockHash};
    }
  }
  const uint64_t slot = s.value().first.slot;
  const auto& front = rules.value().configs.front();

  // What the ledger account must hold for the weeks ahead of all three: below it, an alarm well before any runs out.
  uint64_t weeksOfAll = 0;
  uint64_t spent = 0; // by the top-ups built this read
  for (const Held& h : held) {
    const std::string what = h.what + " (" + std::to_string(h.id) + ")";
    const uint64_t balance = series::rentBalanceOf(viewOf(h.proven, h.program));
    RentStanding standing{h.id, h.what, std::numeric_limits<uint64_t>::max(), 0};
    uint64_t needsNow = 0;     // what pays it through what the series needs
    uint64_t needsTrigger = 0; // ... and half the weeks beyond: below it, a top-up
    uint64_t needsTarget = 0;  // ... and the whole weeks beyond: what a top-up brings it to
    uint64_t target = 0;
    uint64_t weeksOfIt = 0; // its rent for the weeks ahead from now
    for (const auto& c : rules.value().configs) {
      const ledger::program::Network net = networkOf(c);
      auto rent = ledger::chain_tx::programRentFee(c, h.program);
      const auto lives = series::livesThrough(terms.value(), state.value().next + 1, checkWindow, net);
      if (!rent || !lives) {
        return RoeErrorBase(what + ": its rent or the series' windows are out of range");
      }
      const uint64_t weeks = slotsOf(rentWeeks_ * WEEK_SECONDS, net.slotDuration);
      const auto now = series::rentThrough(*lives, slot, rent.value(), net);
      const auto trigger = series::rentThrough(*lives + weeks / 2, slot, rent.value(), net);
      const auto whole = series::rentThrough(*lives + weeks, slot, rent.value(), net);
      const auto ahead = series::rentThrough(slot + weeks, slot, rent.value(), net);
      if (!now || !trigger || !whole || !ahead) {
        return RoeErrorBase(what + ": its rent ahead is out of range");
      }
      needsNow = std::max(needsNow, *now);
      needsTrigger = std::max(needsTrigger, *trigger);
      needsTarget = std::max(needsTarget, *whole);
      target = std::max(target, *lives + weeks);
      standing.needs = std::max(standing.needs, *lives);
      standing.paidThrough = std::min(standing.paidThrough, paidThroughOf(balance, rent.value(), slot, net));
      weeksOfIt = std::max(weeksOfIt, *ahead);
    }
    weeksOfAll = weeksOfAll > std::numeric_limits<uint64_t>::max() - weeksOfIt ? std::numeric_limits<uint64_t>::max()
                                                                               : weeksOfAll + weeksOfIt;
    out.standing.push_back(standing);
    if (balance < needsNow) {
      out.alarms.push_back(what + " is paid through slot " + std::to_string(standing.paidThrough) + ", short of slot " +
                           std::to_string(standing.needs) + " its series needs for its next commitment");
    }

    const auto pending = plan.pending.find(h.id);
    if (pending != plan.pending.end()) {
      // Settled only once its window ended, when it can no longer land: the balance says whether it did, or something
      // else paid enough; before, it could still land beside a top-up built after it. Ended as of the block the
      // balance is proven at, not another read's: a balance from before the window's end could miss it landing.
      const int64_t provenStartS = front.genesisTime + static_cast<int64_t>(h.proven.slot * front.slotDuration);
      if (provenStartS > pending->second.untilSec) {
        if (balance >= needsTrigger) {
          out.settle.push_back(Settle{pending->second.id, SettledEffect::Outcome::Included, out.at.height});
        } else {
          out.settle.push_back(Settle{pending->second.id, SettledEffect::Outcome::Dead, 0});
        }
      }
      continue;
    }
    if (balance >= needsTrigger) {
      continue;
    }
    const uint64_t amount = needsTarget - balance;
    auto built = buildTransfer(rules.value(), genesisHash_, signer_, rentObject(h.id, target, h.proven.slot), h.id,
                               amount, nowS);
    if (!built) {
      return RoeErrorBase(what + "'s rent: " + built.error().message);
    }
    if (out.ledgerBalance < spent + amount) {
      out.alarms.push_back("ledger account " + std::to_string(signer_.account) + " holds " +
                           std::to_string(out.ledgerBalance) + ": " + what + "'s rent ahead takes " +
                           std::to_string(amount) + " and a fee; top it up");
      continue;
    }
    spent += amount;
    out.built.push_back(BuiltRent{h.id, target, h.proven.slot, std::move(built.value())});
  }
  if (out.ledgerBalance < weeksOfAll) {
    out.alarms.push_back("ledger account " + std::to_string(signer_.account) + " holds " +
                         std::to_string(out.ledgerBalance) + ", less than " + std::to_string(rentWeeks_) +
                         " weeks of its accounts' rent (" + std::to_string(weeksOfAll) + "): top it up");
  }
  return out;
}

Roe<std::vector<engine::RecordEffect>> Rent::apply(engine::Bank& bank, const RentRead& read) {
  for (const Settle& s : read.settle) {
    if (bank.book().pendingRecords().count(s.id) == 0) {
      continue; // settled by an earlier read
    }
    if (auto settled = bank.recordSettled(s.id, s.outcome, s.height); !settled) {
      return RoeErrorBase("record " + std::to_string(s.id) + ": " + settled.error().message);
    }
  }
  for (const BuiltRent& b : read.built) {
    auto journaled = bank.recordBuilt(RecordKind::Rent, rentObject(b.account, b.through, b.provenSlot), b.record.bytes,
                                      b.record.untilSec);
    if (!journaled) {
      return RoeErrorBase("account " + std::to_string(b.account) + "'s rent: " + journaled.error().message);
    }
  }
  std::vector<engine::RecordEffect> toSend;
  for (const auto& [account, record] : plan(bank.book()).pending) {
    toSend.push_back(record);
  }
  return toSend;
}

std::vector<SendResult> Rent::send(const std::vector<engine::RecordEffect>& records) {
  std::vector<SendResult> out;
  for (const engine::RecordEffect& record : records) {
    out.push_back(chain_.send(record.bytes));
  }
  return out;
}

} // namespace pp::bank::chain
