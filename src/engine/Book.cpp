#include "bank/engine/Book.h"

#include "bank/engine/PeriodTree.h"

#include "bank/contract/Encoding.h"
#include "bank/contract/Receipt.h"

#include "ledger/program/Bytes.h"
#include "ledger/program/Owner.h"

#include <algorithm>
#include <set>
#include <utility>

namespace pp::bank::engine {

namespace {

namespace program = ledger::program;
namespace owned = ledger::program::owned;
using contract::AccountId;
using contract::CallName;
using contract::EntryKind;
using contract::Refusal;

Refused refused(Refusal code, std::string detail) {
  return Refused(code, std::move(detail));
}

owned::Ids claimIds(const AccountId& id) {
  owned::Ids ids;
  ids.kind = program::Leaf::KIND_CLAIM;
  ids.accountId = id.bytes();
  return ids;
}

owned::Ids holdIds(const HoldTerms& terms) {
  owned::Ids ids;
  ids.kind = program::Leaf::KIND_HOLD;
  ids.accountId = terms.payee.bytes();
  ids.payerId = terms.payer.bytes();
  ids.expirySlot = terms.expirySlot;
  return ids;
}

LeafRef accountRef(const AccountId& id) {
  return LeafRef{LeafRef::Kind::Account, id.bytes(), 0};
}

LeafRef holdRef(uint64_t seq) {
  return LeafRef{LeafRef::Kind::Hold, {}, seq};
}

LeafRef bankRef() {
  return LeafRef{LeafRef::Kind::Bank, {}, 0};
}

/** `capture`'s and `release`'s fields alike. */
struct Spend {
  std::string key;
  uint64_t hold{0};
  uint64_t credited{0};
  std::string nonce;
  std::string authorization;
};

template <CallName CALL>
Spend spendOf(const contract::HoldSpendFields<CALL>& f) {
  return Spend{f.key, f.hold, f.credited, f.nonce, f.authorization};
}

/** `a + b` within a ledger amount, or nothing. */
std::optional<uint64_t> sumOf(uint64_t a, uint64_t b) {
  if (a > program::kMaxAmount || b > program::kMaxAmount - a) {
    return std::nullopt;
  }
  return a + b;
}

/**
 * The owner's authorization for lowering `leaf` (CALLS § Calls that lower a leaf): for this series and domain, the
 * leaf's key and `debited` now (else `stale_debit`), `purpose` and `decrease` the call's, signed by `publicKey` (else
 * `bad_authorization`); then the money there (`insufficient`).
 */
/** The leg lowering `leaf` by `auth`, which it keeps, encoded as signed. */
LegEffect debitEffect(LeafRef ref, const OwnedLeaf& leaf, const program::Authorization& auth) {
  return LegEffect{std::move(ref), leaf.debitLeg(auth), {}, {}, auth.encode()};
}

ResultOrError<program::Authorization, Refused> authorized(const OwnedLeaf& leaf, std::string_view encoded,
                                                          uint64_t series, const std::string& purpose,
                                                          uint64_t decrease, const std::string& publicKey) {
  auto decoded = program::Authorization::decode(encoded);
  if (!decoded) {
    return refused(Refusal::BadAuthorization, "authorization: " + decoded.error().message);
  }
  auto auth = std::move(decoded.value());
  if (!auth.checkShape() || auth.series != series || auth.domain != contract::STATEMENT_DOMAIN) {
    return refused(Refusal::BadAuthorization, "authorization: not for this series");
  }
  if (auth.key != leaf.key() || auth.prevDebited != leaf.debited()) {
    Refused stale = refused(Refusal::StaleDebit, "authorization: not over the leaf now");
    stale.period = leaf.period();
    stale.amount = leaf.amount();
    stale.debited = leaf.debited();
    stale.lastAuth = leaf.lastAuth();
    return stale;
  }
  if (auth.purpose != purpose || auth.decrease != decrease) {
    return refused(Refusal::BadAuthorization, "authorization: another purpose or fee");
  }
  if (!auth.verify(publicKey)) {
    return refused(Refusal::BadAuthorization, "authorization: not the owner's signature");
  }
  if (decrease > leaf.amount()) {
    return refused(Refusal::Insufficient, "available too small");
  }
  return auth;
}

} // namespace

uint64_t BookConfig::feeOf(CallName call) const {
  const auto it = fees.find(call);
  return it == fees.end() ? 0 : it->second;
}

Book::Book(BookConfig config, Periods periods)
    : config_(std::move(config)),
      periods_(std::move(periods)),
      bankLeaf_(claimIds(config_.bankAccount), config_.bankState, config_.openPeriod),
      headHash_(owned::zeros()) {}

const Account* Book::account(const AccountId& id) const {
  const auto it = accounts_.find(id.bytes());
  return it == accounts_.end() ? nullptr : &it->second;
}

const Hold* Book::hold(uint64_t seq) const {
  const auto it = holds_.find(seq);
  return it == holds_.end() ? nullptr : &it->second;
}

const Movement* Book::movement(uint64_t seq) const {
  const auto it = movements_.find(seq);
  return it == movements_.end() ? nullptr : &it->second;
}

std::vector<uint64_t> Book::entriesOf(const AccountId& id) const {
  const auto it = entriesOf_.find(id.bytes());
  return it == entriesOf_.end() ? std::vector<uint64_t>{} : it->second;
}

Balances Book::balances(const AccountId& id, uint64_t period) const {
  Balances out;
  out.period = period;
  if (account(id)) {
    out.available = leafAt(accountRef(id), period).amount();
  }
  for (const auto& [seq, h] : holds_) {
    if (h.terms.payer == id) {
      out.held += h.leaf.amount();
    }
  }
  return out;
}

std::optional<ResultOrError<uint64_t, Refused>> Book::repeatOf(const AccountId& id, std::string_view key,
                                                               std::string_view callHash) const {
  const auto account = keys_.find(id.bytes());
  if (account == keys_.end()) {
    return std::nullopt;
  }
  const auto seen = account->second.find(std::string(key));
  if (seen == account->second.end()) {
    return std::nullopt;
  }
  if (seen->second.first != callHash) {
    return ResultOrError<uint64_t, Refused>(refused(Refusal::KeyReused, "key: used with other fields"));
  }
  return ResultOrError<uint64_t, Refused>(seen->second.second);
}

std::string Book::callHash(const contract::SignedCall& call) {
  program::Writer w;
  w.lenUtf8(contract::nameOf(call.call())).lenBytes(call.fieldBytes());
  return program::taggedHash("pp-bank/call-fields/v1", w.bytes());
}

OwnedLeaf Book::leafAt(const LeafRef& ref, uint64_t period) const {
  OwnedLeaf leaf = leafOf(ref);
  leaf.bringTo(period);
  return leaf;
}

OwnedLeaf& Book::leafOf(const LeafRef& ref) {
  return const_cast<OwnedLeaf&>(std::as_const(*this).leafOf(ref));
}

const OwnedLeaf& Book::leafOf(const LeafRef& ref) const {
  switch (ref.kind) {
    case LeafRef::Kind::Account:
      return accounts_.at(ref.account).leaf;
    case LeafRef::Kind::Hold:
      return holds_.at(ref.hold).leaf;
    case LeafRef::Kind::Bank:
      break;
  }
  return bankLeaf_;
}

bool Book::keyTaken(const owned::Ids& ids, const std::string& state, uint64_t period) const {
  const std::string key = ids.keyFor(owned::saltOf(state));
  const auto taken = [&](const OwnedLeaf& leaf) {
    if (leaf.period() > period) {
      return false;
    }
    OwnedLeaf at = leaf;
    at.bringTo(period);
    return at.key() == key;
  };
  if (taken(bankLeaf_)) {
    return true;
  }
  for (const auto& [id, a] : accounts_) {
    if (taken(a.leaf)) {
      return true;
    }
  }
  for (const auto& [seq, h] : holds_) {
    if (taken(h.leaf)) {
      return true;
    }
  }
  return std::any_of(retired_.begin(), retired_.end(),
                     [&](const OwnedLeaf& leaf) { return leaf.period() == period && leaf.key() == key; });
}

std::optional<uint64_t> Book::firstPeriodAfter(uint64_t slot) const {
  const auto& terms = periods_.terms();
  if (terms.periodSlots == 0) {
    return std::nullopt;
  }
  if (slot < terms.startSlot) {
    return 0;
  }
  return (slot - terms.startSlot) / terms.periodSlots + 1;
}

contract::Entry Book::nextEntry(EntryKind kind, std::string key, std::string reference, int64_t nowMs) const {
  contract::Entry entry;
  entry.seq = headSeq_ + 1;
  entry.prevHash = headHash_;
  entry.kind = kind;
  entry.key = std::move(key);
  entry.reference = std::move(reference);
  entry.timeMs = nowMs;
  return entry;
}

void Book::finish(EntryEffect& effect) const {
  effect.entry.legHashes.clear();
  for (const auto& leg : effect.legs) {
    effect.entry.legHashes.push_back(leg.leg.hash());
  }
}

ResultOrError<OpenEffect, Refused> Book::decideOpen(const contract::SignedCall& call, uint64_t period) const {
  const auto& f = std::get<contract::OpenFields>(call.fields);
  if (const auto* a = account(call.account)) {
    if (a->openState != f.state) {
      return refused(Refusal::KeyReused, "open: this key opened with another state");
    }
    return OpenEffect{call.account, a->publicKey, a->openState, a->openPeriod};
  }
  if (closing_) {
    return refused(Refusal::Frozen, "open: the bank is closing");
  }
  if (keyTaken(claimIds(call.account), f.state, period)) {
    return refused(Refusal::StateReused, "open: the state gives a leaf key the bank has");
  }
  return OpenEffect{call.account, f.publicKey.substr(1), f.state, period};
}

ResultOrError<EntryEffect, Refused> Book::decideEntry(const contract::SignedCall& call, int64_t nowMs) const {
  const auto period = bookPeriod(nowMs);
  if (!period) {
    return refused(Refusal::Busy, "before the series' first period");
  }
  if (overdue(nowMs)) {
    // Nothing is written in the next period before this one's deposits are all in it (DESIGN § 2).
    Refused wait(Refusal::Busy, "period " + std::to_string(*period) + " is closing: its deposits are being read");
    wait.retryAfterS = std::max<uint64_t>(1, periods_.clock().slotMs / 1000);
    return wait;
  }
  const auto p = *period;
  if (closing_ && p > *closing_) {
    return refused(Refusal::Frozen, "the bank closed with period " + std::to_string(*closing_));
  }
  const Account* caller = account(call.account);
  if (!caller) {
    return refused(Refusal::UnknownAccount, "account: not here");
  }
  const auto fee = config_.feeOf(call.call());
  const auto& callerId = call.account;
  const auto& series = config_.series;

  EntryEffect effect;
  effect.period = p;
  effect.caller = callerId;
  effect.callHash = callHash(call);

  // The credit's other side: an account here (`unknown_payee`), never the caller itself (a payment to oneself is a
  // `move`).
  const auto payeeAccount = [&](const AccountId& payee) -> ResultOrError<const Account*, Refused> {
    if (payee == callerId) {
      return refused(Refusal::InvalidRequest, "payee: the caller itself");
    }
    const Account* a = account(payee);
    if (!a) {
      return refused(Refusal::UnknownPayee, "payee: not here");
    }
    return a;
  };
  // No credit is refused for the cap, which counts only deposits (BA019): only a sum past a u64.
  const auto creditLeg = [&](const LeafRef& ref, uint64_t amount,
                             const std::string& creditId) -> ResultOrError<LegEffect, Refused> {
    const OwnedLeaf leaf = leafAt(ref, p);
    if (!sumOf(leaf.amount(), amount)) {
      return refused(Refusal::InvalidRequest, "credited: the payee's amount would pass a u64");
    }
    return LegEffect{ref, leaf.creditLeg(amount), creditId, {}};
  };
  const auto feeLeg = [&](const std::string& creditId) {
    return LegEffect{bankRef(), leafAt(bankRef(), p).creditLeg(fee), creditId, {}};
  };

  switch (call.call()) {
    case CallName::Transfer:
    case CallName::Refund: {
      AccountId payee = callerId;
      std::string key;
      std::string nonce;
      std::string encoded;
      uint64_t credited = 0;
      if (const auto* f = std::get_if<contract::TransferFields>(&call.fields)) {
        payee = f->payee;
        key = f->key;
        nonce = f->nonce;
        encoded = f->authorization;
        credited = f->credited;
      } else {
        const auto& r = std::get<contract::RefundFields>(call.fields);
        // The original: a movement to the caller, its refunds within what it credited.
        const Movement* original = movement(r.original);
        if (!original || original->payee != callerId) {
          return refused(Refusal::InvalidRequest, "original: not a movement to the caller");
        }
        const auto total = sumOf(original->refunded, r.credited);
        if (!total || *total > original->credited) {
          return refused(Refusal::InvalidRequest, "credited: past what the original credited");
        }
        payee = original->payer;
        key = r.key;
        nonce = r.nonce;
        encoded = r.authorization;
        credited = r.credited;
        effect.refundOf = r.original;
      }
      auto target = payeeAccount(payee);
      if (!target) {
        return target.error();
      }
      const auto decrease = sumOf(credited, fee);
      if (credited == 0 || !decrease) {
        return refused(Refusal::InvalidRequest, "credited: 1 to a ledger amount");
      }
      const OwnedLeaf leaf = leafAt(accountRef(callerId), p);
      auto auth = authorized(leaf, encoded, series, owned::creditPurposeToClaim(payee.bytes(), credited, nonce),
                             *decrease, caller->publicKey);
      if (!auth) {
        return auth.error();
      }
      const auto creditId = owned::authCreditId(auth->id());
      effect.entry =
          nextEntry(call.call() == CallName::Transfer ? EntryKind::Transfer : EntryKind::Refund, key, "", nowMs);
      effect.legs.push_back(debitEffect(accountRef(callerId), leaf, *auth));
      auto credit = creditLeg(accountRef(payee), credited, creditId);
      if (!credit) {
        return credit.error();
      }
      effect.legs.push_back(std::move(credit.value()));
      if (call.call() == CallName::Transfer) {
        effect.payer = callerId;
        effect.payee = payee;
      }
      effect.credited = credited;
      if (fee > 0) {
        effect.legs.push_back(feeLeg(creditId));
      }
      break;
    }
    case CallName::Move: {
      const auto& f = std::get<contract::MoveFields>(call.fields);
      const OwnedLeaf leaf = leafAt(accountRef(callerId), p);
      // The whole leaf moves: what was signed over must be its amount now (else sign again over the latest receipt).
      if (leaf.amount() < fee || f.credited != leaf.amount() - fee) {
        Refused stale = refused(Refusal::StaleDebit, "credited: not the leaf's amount less the fee");
        stale.period = p;
        stale.amount = leaf.amount();
        stale.debited = leaf.debited();
        stale.lastAuth = leaf.lastAuth();
        return stale;
      }
      auto auth =
          authorized(leaf, f.authorization, series, owned::creditPurposeToClaim(callerId.bytes(), f.credited, f.nonce),
                     leaf.amount(), caller->publicKey);
      if (!auth) {
        return auth.error();
      }
      if (keyTaken(claimIds(callerId), f.newState, p)) {
        return refused(Refusal::StateReused, "new_state: gives a leaf key the bank has");
      }
      const auto creditId = owned::authCreditId(auth->id());
      effect.entry = nextEntry(EntryKind::Move, f.key, "", nowMs);
      effect.legs.push_back(debitEffect(accountRef(callerId), leaf, *auth));
      const OwnedLeaf fresh(claimIds(callerId), f.newState, p);
      effect.legs.push_back(LegEffect{accountRef(callerId), fresh.creditLeg(f.credited), creditId, {}});
      effect.moveState = f.newState;
      if (fee > 0) {
        effect.legs.push_back(feeLeg(creditId));
      }
      break;
    }
    case CallName::Withdraw: {
      const auto& f = std::get<contract::WithdrawFields>(call.fields);
      const auto decrease = sumOf(f.amount, fee);
      if (f.amount == 0 || !decrease) {
        return refused(Refusal::InvalidRequest, "amount: 1 to a ledger amount");
      }
      const OwnedLeaf leaf = leafAt(accountRef(callerId), p);
      auto auth =
          authorized(leaf, f.authorization, series, owned::payoutPurpose(config_.vault, f.amount, f.destination),
                     *decrease, caller->publicKey);
      if (!auth) {
        return auth.error();
      }
      effect.entry = nextEntry(EntryKind::Withdraw, f.key, "", nowMs);
      effect.legs.push_back(debitEffect(accountRef(callerId), leaf, *auth));
      if (fee > 0) {
        effect.legs.push_back(feeLeg(owned::authCreditId(auth->id())));
      }
      effect.payoutAmount = f.amount;
      effect.payoutDestination = f.destination;
      break;
    }
    case CallName::Hold: {
      const auto& f = std::get<contract::HoldFields>(call.fields);
      auto target = payeeAccount(f.payee);
      if (!target) {
        return target.error();
      }
      // A hold expires no earlier than the period it is placed in starts, so its release signed ahead is for a period
      // still to come.
      const auto releasePeriod = firstPeriodAfter(f.expirySlot);
      if (!releasePeriod || *releasePeriod <= p) {
        return refused(Refusal::InvalidRequest, "expiry_slot: before this period");
      }
      // Its end no further ahead of the bank's clock than the longest hold it states (pp-specs outside-time, rule
      // 2b): the payer sets the end, the bank's clock judges it. The clock has a slot here: `bookPeriod` found a period
      // for it above, which it cannot before genesis.
      const auto slot = periods_.clock().slotAt(nowMs);
      if (!slot || (f.expirySlot > *slot && f.expirySlot - *slot > holdMaxSlots())) {
        return refused(Refusal::InvalidRequest,
                       "expiry_slot: past the longest hold, " + std::to_string(holdMaxSlots()) + " slots from now");
      }
      const auto decrease = sumOf(f.credited, fee);
      if (f.credited == 0 || !decrease) {
        return refused(Refusal::InvalidRequest, "credited: 1 to a ledger amount");
      }
      HoldTerms terms{callerId, f.payee, f.expirySlot, f.holdState, {}, 0};
      const auto ids = holdIds(terms);
      if (keyTaken(ids, f.holdState, p)) {
        return refused(Refusal::StateReused, "hold_state: gives a leaf key the bank has");
      }
      const OwnedLeaf leaf = leafAt(accountRef(callerId), p);
      auto auth =
          authorized(leaf, f.authorization, series,
                     owned::creditPurposeToHold(callerId.bytes(), f.payee.bytes(), f.expirySlot, f.credited, f.nonce),
                     *decrease, caller->publicKey);
      if (!auth) {
        return auth.error();
      }
      if (!f.release.empty()) {
        // The release signed ahead (CALLS): the hold's leaf in its first period after expiry, nothing lowered yet,
        // all of it, to the payer less the release fee as `describe` states it now, signed by the payer.
        const auto releaseFee = config_.feeOf(CallName::Release);
        auto ahead = program::Authorization::decode(f.release);
        const std::string key = ids.keyFor(owned::saltOf(owned::stateAfter(f.holdState, *releasePeriod - p)));
        if (!ahead || f.credited < releaseFee || !ahead->checkShape() || ahead->series != series ||
            ahead->domain != contract::STATEMENT_DOMAIN || ahead->key != key || ahead->prevDebited != 0 ||
            ahead->decrease != f.credited ||
            ahead->purpose != owned::creditPurposeToClaim(callerId.bytes(), f.credited - releaseFee, f.releaseNonce) ||
            !ahead->verify(caller->publicKey)) {
          return refused(Refusal::BadAuthorization, "release: not the payer's release of this hold");
        }
        terms.releaseAhead = f.release;
        terms.releaseFee = releaseFee;
      }
      const auto creditId = owned::authCreditId(auth->id());
      effect.entry = nextEntry(EntryKind::Hold, f.key, f.reference, nowMs);
      effect.legs.push_back(debitEffect(accountRef(callerId), leaf, *auth));
      const OwnedLeaf holdLeaf(ids, f.holdState, p);
      effect.legs.push_back(LegEffect{holdRef(effect.entry.seq), holdLeaf.creditLeg(f.credited), creditId, {}});
      if (fee > 0) {
        effect.legs.push_back(feeLeg(creditId));
      }
      effect.newHold = std::move(terms);
      break;
    }
    case CallName::Capture:
    case CallName::Release: {
      const bool capture = call.call() == CallName::Capture;
      const Spend f = capture ? spendOf(std::get<contract::CaptureFields>(call.fields))
                              : spendOf(std::get<contract::ReleaseFields>(call.fields));
      const Hold* h = hold(f.hold);
      if (!h) {
        return refused(Refusal::HoldGone, "hold: not here");
      }
      const OwnedLeaf leaf = leafAt(holdRef(f.hold), p);
      if (leaf.amount() == 0) {
        return refused(Refusal::HoldGone, "hold: empty");
      }
      // Its payee lowers it; its payer too, to itself, in a period that starts after its expiry (PG034).
      const auto periodStart = periods_.startOf(p);
      const bool owner =
          capture ? h->terms.payee == callerId : periodStart && leaf.ids().ownedBy(caller->publicKey, *periodStart);
      if (!owner) {
        return refused(Refusal::BadAuthorization, "hold: not the caller's to lower");
      }
      const AccountId& to = capture ? h->terms.payee : h->terms.payer;
      const auto decrease = sumOf(f.credited, fee);
      if (f.credited == 0 || !decrease) {
        return refused(Refusal::InvalidRequest, "credited: 1 to a ledger amount");
      }
      auto auth =
          authorized(leaf, f.authorization, series, owned::creditPurposeToClaim(to.bytes(), f.credited, f.nonce),
                     *decrease, caller->publicKey);
      if (!auth) {
        return auth.error();
      }
      const auto creditId = owned::authCreditId(auth->id());
      effect.entry = nextEntry(capture ? EntryKind::Capture : EntryKind::Release, f.key, "", nowMs);
      effect.legs.push_back(debitEffect(holdRef(f.hold), leaf, *auth));
      auto credit = creditLeg(accountRef(to), f.credited, creditId);
      if (!credit) {
        return credit.error();
      }
      effect.legs.push_back(std::move(credit.value()));
      if (capture) {
        effect.payer = h->terms.payer;
        effect.payee = h->terms.payee;
      }
      effect.credited = f.credited;
      if (fee > 0) {
        effect.legs.push_back(feeLeg(creditId));
      }
      break;
    }
    default:
      return refused(Refusal::InvalidRequest, "not a call that lowers a leaf");
  }
  finish(effect);
  return effect;
}

ResultOrError<EntryEffect, Refused> Book::decideDeposit(const AccountId& id, uint64_t number, uint64_t amount,
                                                        int64_t nowMs) const {
  const auto period = bookPeriod(nowMs);
  if (!period || !account(id)) {
    return refused(Refusal::UnknownAccount, "deposit: no account or period");
  }
  const OwnedLeaf leaf = leafAt(accountRef(id), *period);
  const auto after = sumOf(leaf.amount(), amount);
  // The cap counts deposits (BA019). Crediting up to it and returning the rest is the vault's, in phase 3; until then a
  // deposit past it is not credited.
  if (amount == 0 || !after || *after > config_.cap) {
    return refused(Refusal::InvalidRequest, "deposit: past the cap (its return comes with phase 3)");
  }
  EntryEffect effect;
  effect.period = *period;
  effect.entry = nextEntry(EntryKind::Deposit, "", contract::decimal(number), nowMs);
  effect.legs.push_back(
      LegEffect{accountRef(id), leaf.creditLeg(amount), owned::depositCreditId(config_.vault, number), {}});
  finish(effect);
  return effect;
}

std::optional<EntryEffect> Book::dueRelease(uint64_t seq, int64_t nowMs) const {
  const Hold* h = hold(seq);
  const auto period = bookPeriod(nowMs);
  if (!h || h->terms.releaseAhead.empty() || h->captured || !period ||
      firstPeriodAfter(h->terms.expirySlot) != period) {
    return std::nullopt;
  }
  // Never past the final commitment (DESIGN § 2, "Closing, step by step"): a statement the receipt key signs there
  // would answer no `included` challenge. A release due after the closing period is dead, as one not applied in its
  // period is (CALLS); the hold's leaf goes into the final tree as it stands, and the ledger's rule for a hold's leaf
  // says who claims it from the distributions.
  if (closing_ && *period > *closing_) {
    return std::nullopt;
  }
  const OwnedLeaf leaf = leafAt(holdRef(seq), *period);
  auto auth = program::Authorization::decode(h->terms.releaseAhead);
  if (!auth || leaf.debited() != 0 || auth->key != leaf.key() || auth->decrease != leaf.amount() ||
      leaf.amount() < h->terms.releaseFee) {
    return std::nullopt;
  }
  const auto creditId = owned::authCreditId(auth->id());
  EntryEffect effect;
  effect.period = *period;
  effect.entry = nextEntry(EntryKind::Release, "", "", nowMs);
  effect.legs.push_back(debitEffect(holdRef(seq), leaf, *auth));
  const OwnedLeaf payer = leafAt(accountRef(h->terms.payer), *period);
  effect.legs.push_back(
      LegEffect{accountRef(h->terms.payer), payer.creditLeg(leaf.amount() - h->terms.releaseFee), creditId, {}});
  if (h->terms.releaseFee > 0) {
    effect.legs.push_back(
        LegEffect{bankRef(), leafAt(bankRef(), *period).creditLeg(h->terms.releaseFee), creditId, {}});
  }
  finish(effect);
  return effect;
}

std::vector<uint64_t> Book::holdsWithReleaseAhead() const {
  std::vector<uint64_t> out;
  for (const auto& [seq, h] : holds_) {
    if (!h.terms.releaseAhead.empty()) {
      out.push_back(seq);
    }
  }
  return out;
}

const DepositRef* Book::depositRef(const std::string& reference) const {
  const auto it = refs_.find(reference);
  return it == refs_.end() ? nullptr : &it->second;
}

RefChoice Book::decideRef(const contract::AccountId& id, const std::string& nonce) const {
  std::string reference = ledger::program::owned::depositReference(id.bytes(), nonce);
  if (const DepositRef* known = depositRef(reference); known != nullptr && known->account == id) {
    return {std::move(reference), nonce, std::nullopt};
  }
  std::optional<std::string> oldestOpen;
  uint64_t open = 0;
  if (const auto it = refsOf_.find(id.bytes()); it != refsOf_.end()) {
    for (const auto& r : it->second) {
      if (!refs_.at(r).used) {
        ++open;
        if (!oldestOpen) {
          oldestOpen = r;
        }
      }
    }
  }
  if (open >= config_.openRefs && oldestOpen) {
    return {*oldestOpen, refs_.at(*oldestOpen).nonce, std::nullopt};
  }
  return {reference, nonce, RefEffect{id, nonce, reference}};
}

uint64_t Book::holdMaxSlots() const {
  return std::max<uint64_t>(1, config_.holdMaxMs / std::max<uint64_t>(1, periods_.clock().slotMs));
}

std::optional<uint64_t> Book::bookPeriod(int64_t nowMs) const {
  const auto period = periods_.periodAt(nowMs);
  if (!period || !config_.closesByChain) {
    return period;
  }
  return std::min(*period, firstOpen());
}

bool Book::overdue(int64_t nowMs) const {
  const auto period = periods_.periodAt(nowMs);
  return config_.closesByChain && period && *period > firstOpen();
}

std::optional<uint64_t> Book::closedDeposits(uint64_t period) const {
  const auto it = closed_.find(period);
  return it == closed_.end() ? std::nullopt : std::optional<uint64_t>(it->second);
}

ResultOrError<CloseEffect, Refused> Book::decideClose(uint64_t due, uint64_t readSlot, int64_t nowMs) const {
  const uint64_t p = firstOpen();
  const auto now = periods_.periodAt(nowMs);
  const auto start = periods_.startOf(p);
  if (!config_.closesByChain || !now || *now <= p || !start) {
    return refused(Refusal::InvalidRequest, "close: period " + std::to_string(p) + " has not ended");
  }
  if (readSlot < *start) {
    return refused(Refusal::Busy, "close: the vault was read before period " + std::to_string(p) + " started");
  }
  if (due > depositsFrom_) {
    return refused(Refusal::Busy, "close: deposits " + std::to_string(depositsFrom_) + " to " +
                                      std::to_string(due - 1) + " are due in period " + std::to_string(p));
  }
  return CloseEffect{p, depositsFrom_};
}

const DepositEffect* Book::deposit(uint64_t number) const {
  const auto it = deposits_.find(number);
  return it == deposits_.end() ? nullptr : &it->second;
}

ResultOrError<DepositEffect, Refused> Book::decideSeen(const SeenDeposit& d, int64_t nowMs) const {
  if (d.number != depositsFrom_) {
    return refused(Refusal::InvalidRequest,
                   "deposit " + std::to_string(d.number) + ": the next is " + std::to_string(depositsFrom_));
  }
  if (d.reference.size() != 32) {
    return refused(Refusal::InvalidRequest, "deposit " + std::to_string(d.number) + " is not one");
  }
  DepositEffect effect;
  effect.deposit = d;
  if (d.amount == 0) {
    // Nothing left in it when first read (refunded by anyone after the vault's close, say): seen, so the next is read,
    // and nothing to credit or return.
    return effect;
  }
  const DepositRef* ref = depositRef(d.reference);
  if (ref == nullptr || account(ref->account) == nullptr) {
    return effect;
  }
  effect.account = ref->account;
  const auto period = bookPeriod(nowMs);
  if (!period) {
    return refused(Refusal::Busy, "deposit: before the series' first period");
  }
  // The cap counts deposits (BA019): up to it, the rest returned; into an account past it, all returned. A closing
  // bank takes no new money: all returned.
  const uint64_t has = leafAt(accountRef(ref->account), *period).amount();
  effect.credited = closing_ || has >= config_.cap ? 0 : std::min(d.amount, config_.cap - has);
  if (effect.credited > 0) {
    auto credit = decideDeposit(ref->account, d.number, effect.credited, nowMs);
    if (!credit) {
      return credit.error();
    }
    effect.credit = std::move(credit.value());
  }
  return effect;
}

ClosedPeriod Book::takePeriod(uint64_t p) const {
  ClosedPeriod out;
  out.period = p;
  out.lastSequence = lastStatement_;
  out.statements = statements_;
  const auto take = [&](const OwnedLeaf& leaf) {
    if (leaf.period() > p) {
      out.fault = "a leaf had moved to period " + std::to_string(leaf.period()) + " when period " + std::to_string(p) +
                  " closed";
      return;
    }
    OwnedLeaf at = leaf;
    at.bringTo(p);
    out.leaves.push_back(std::move(at));
  };
  for (const auto& [id, a] : accounts_) {
    take(a.leaf);
  }
  // An emptied leaf (a hold's, or one an account moved away from) stays while the series keeps the period of its last
  // statement: a `holds` challenge of that statement may target any later kept period, and only the leaf, at 0, with
  // its `debited`, answers it (no later statement names it).
  const uint64_t kept = this->kept();
  const auto stays = [&](const OwnedLeaf& leaf) { return leaf.amount() > 0 || p < leaf.period() + kept; };
  for (const auto& [seq, h] : holds_) {
    if (stays(h.leaf)) {
      take(h.leaf);
    }
  }
  take(bankLeaf_);
  for (const OwnedLeaf& leaf : retired_) {
    if (stays(leaf)) {
      take(leaf);
    }
  }
  std::sort(out.leaves.begin(), out.leaves.end(),
            [](const OwnedLeaf& a, const OwnedLeaf& b) { return a.key() < b.key(); });
  return out;
}

uint64_t Book::kept() const {
  return periods_.terms().kept == 0 ? ledger::program::series::Params::MAX_KEPT : periods_.terms().kept;
}

std::shared_ptr<const ClosedPeriod> Book::closedPeriod(uint64_t period) const {
  const auto it = closedPeriods_.find(period);
  return it == closedPeriods_.end() ? nullptr : it->second;
}

std::vector<OwedReturn> Book::returnsOwed() const {
  // Once the closing period is closed, a deposit past its count is no commitment's: the vault refuses its return once
  // the series ended, and the close refunds it (projects/ledger DESIGN § 2, "Closing, step by step").
  const std::optional<uint64_t> counted = closing_ ? closedDeposits(*closing_) : std::nullopt;
  std::vector<OwedReturn> out;
  for (const uint64_t number : owedReturns_) {
    if (counted && number >= *counted) {
      continue;
    }
    out.push_back(OwedReturn{number, deposits_.at(number).credited});
  }
  return out;
}

std::optional<uint64_t> Book::includedAt(uint64_t id) const {
  const auto it = included_.find(id);
  return it == included_.end() ? std::nullopt : std::optional<uint64_t>(it->second);
}

ResultOrError<RecordEffect, RoeErrorBase> Book::decideRecord(RecordKind kind, std::string object, std::string bytes,
                                                             int64_t untilSec) const {
  const uint64_t id = recordId(kind, object);
  if (pending_.count(id) != 0) {
    return RoeErrorBase("record " + std::to_string(id) + " is pending: it is sent again as it is, not rebuilt");
  }
  if (included_.count(id) != 0) {
    return RoeErrorBase("record " + std::to_string(id) + " is in block " + std::to_string(included_.at(id)));
  }
  if (bytes.empty() || untilSec <= 0) {
    return RoeErrorBase("a record has its bytes and its window's end");
  }
  return RecordEffect{kind, std::move(object), id, std::move(bytes), untilSec};
}

ResultOrError<WithdrawnEffect, RoeErrorBase> Book::decideWithdrawn(uint64_t seq, uint64_t payout) const {
  if (std::none_of(owed_.begin(), owed_.end(), [&](const OwedPayout& o) { return o.seq == seq; })) {
    return RoeErrorBase("withdrawal " + std::to_string(seq) + " is not owed");
  }
  return WithdrawnEffect{seq, payout};
}

ResultOrError<FollowedEffect, RoeErrorBase> Book::decideFollowed(uint64_t height, std::string hash,
                                                                 std::vector<uint64_t> challenges) const {
  if ((followed_ && height <= followed_->first) || hash.empty()) {
    return RoeErrorBase("the follower is at block " + std::to_string(followed_ ? followed_->first : 0) +
                        "; a step moves on");
  }
  return FollowedEffect{height, std::move(hash), std::move(challenges)};
}

ResultOrError<ClosingEffect, RoeErrorBase> Book::decideClosing(uint64_t last, int64_t nowMs) const {
  if (!config_.closesByChain) {
    return RoeErrorBase("closing: the bank commits to no ledger");
  }
  if (closing_) {
    if (*closing_ != last) {
      return RoeErrorBase("closing: the bank closes with period " + std::to_string(*closing_) + " already");
    }
    return ClosingEffect{last};
  }
  const uint64_t open = firstOpen();
  const auto now = bookPeriod(nowMs);
  if (last < open || (now && last < *now)) {
    return RoeErrorBase("closing: period " + std::to_string(last) +
                        " has begun to close; the first it can end with is " +
                        std::to_string(std::max(open, now.value_or(open))));
  }
  return ClosingEffect{last};
}

ResultOrError<ChallengeEndedEffect, RoeErrorBase> Book::decideChallengeEnded(uint64_t account) const {
  if (challenges_.count(account) == 0) {
    return RoeErrorBase("challenge " + std::to_string(account) + " is not open");
  }
  return ChallengeEndedEffect{account};
}

ResultOrError<SettledEffect, RoeErrorBase> Book::decideSettled(uint64_t id, SettledEffect::Outcome outcome,
                                                               uint64_t height) const {
  if (pending_.count(id) == 0) {
    return RoeErrorBase("record " + std::to_string(id) + " is not pending");
  }
  return SettledEffect{id, outcome, outcome == SettledEffect::Outcome::Included ? height : 0};
}

void Book::apply(const Effect& effect) {
  if (const auto* withdrawn = std::get_if<WithdrawnEffect>(&effect)) {
    std::erase_if(owed_, [&](const OwedPayout& o) { return o.seq == withdrawn->seq; });
    withdrawn_[withdrawn->seq] = withdrawn->payout;
    return;
  }
  if (const auto* followed = std::get_if<FollowedEffect>(&effect)) {
    followed_ = std::make_pair(followed->height, followed->hash);
    challenges_.insert(followed->challenges.begin(), followed->challenges.end());
    return;
  }
  if (const auto* ended = std::get_if<ChallengeEndedEffect>(&effect)) {
    challenges_.erase(ended->account);
    return;
  }
  if (const auto* closing = std::get_if<ClosingEffect>(&effect)) {
    closing_ = closing->last;
    return;
  }
  if (const auto* close = std::get_if<CloseEffect>(&effect)) {
    lastClosed_ = close->period;
    closed_[close->period] = close->deposits;
    ClosedPeriod taken = takePeriod(close->period);
    if (taken.fault.empty()) {
      if (auto tree = periodTree(taken)) {
        taken.root = ClosedPeriod::Root{tree->root().hash, tree->root().sum, tree->depth()};
      }
    }
    closedPeriods_[close->period] = std::make_shared<const ClosedPeriod>(std::move(taken));
    statements_.clear();
    // The most a series keeps (pp-ledger series::Params::MAX_KEPT): older trees are no longer asked of.
    while (closedPeriods_.size() > 1024) {
      closedPeriods_.erase(closedPeriods_.begin());
    }
    return;
  }
  if (const auto* seen = std::get_if<DepositEffect>(&effect)) {
    if (seen->credit) {
      apply(Effect(*seen->credit));
    }
    if (seen->account) {
      if (auto it = refs_.find(seen->deposit.reference); it != refs_.end()) {
        it->second.used = true;
      }
    }
    depositsFrom_ = std::max(depositsFrom_, seen->deposit.number + 1);
    deposits_[seen->deposit.number] = *seen;
    if (seen->returned() > 0) {
      owedReturns_.insert(seen->deposit.number);
    }
    return;
  }
  if (const auto* ref = std::get_if<RefEffect>(&effect)) {
    if (refs_.emplace(ref->reference, DepositRef{ref->account, ref->nonce, false}).second) {
      refsOf_[ref->account.bytes()].push_back(ref->reference);
    }
    return;
  }
  if (const auto* record = std::get_if<RecordEffect>(&effect)) {
    pending_.emplace(record->id, *record);
    return;
  }
  if (const auto* settled = std::get_if<SettledEffect>(&effect)) {
    const auto it = pending_.find(settled->id);
    if (it == pending_.end()) {
      return;
    }
    if (settled->outcome == SettledEffect::Outcome::Included) {
      included_.emplace(settled->id, settled->height);
      if (it->second.kind == RecordKind::Return) {
        if (const auto number = numberOf(it->second.object)) {
          owedReturns_.erase(*number);
          returnsIncluded_[*number] = settled->height;
        }
      }
    }
    pending_.erase(it);
    return;
  }
  if (const auto* open = std::get_if<OpenEffect>(&effect)) {
    if (!account(open->account)) {
      accounts_.emplace(open->account.bytes(), Account{open->publicKey, open->state, open->period,
                                                       OwnedLeaf(claimIds(open->account), open->state, open->period)});
    }
    return;
  }
  const auto& e = std::get<EntryEffect>(effect);
  const auto seq = e.entry.seq;
  const auto entryHash = e.entry.hash();
  {
    const uint64_t kept = this->kept();
    std::erase_if(retired_, [&](const OwnedLeaf& leaf) { return leaf.period() + kept <= e.period; });
  }
  if (e.newHold) {
    holds_.emplace(seq, Hold{*e.newHold, OwnedLeaf(holdIds(*e.newHold), e.newHold->state, e.period), false});
  }
  std::set<std::string> parties;
  for (size_t i = 0; i < e.legs.size(); ++i) {
    const auto& leg = e.legs[i];
    OwnedLeaf& leaf = leafOf(leg.leaf);
    leaf.bringTo(e.period);
    leaf.apply(leg.leg, entryHash, leg.creditId, leg.authorization);
    if (const auto sequence = contract::legSequence(seq, i)) {
      statements_.push_back(ClosedPeriod::Statement{*sequence, contract::legContentHash(leg.leg, entryHash)});
      lastStatement_ = *sequence;
    }
    if (i == 0 && e.moveState) {
      // The old leaf is lowered to nothing and stays to its period's end; the account's leaf is the fresh one.
      Account& a = accounts_.at(leg.leaf.account);
      retired_.push_back(a.leaf);
      a.leaf = OwnedLeaf(a.leaf.ids(), *e.moveState, e.period);
    }
    if (leg.leaf.kind == LeafRef::Kind::Account) {
      parties.insert(leg.leaf.account);
    } else if (leg.leaf.kind == LeafRef::Kind::Hold) {
      Hold& h = holds_.at(leg.leaf.hold);
      parties.insert(h.terms.payer.bytes());
      parties.insert(h.terms.payee.bytes());
      if (!e.newHold) {
        // Anything but its opening ends a release signed ahead: it applies only first, and only to all of it.
        h.terms.releaseAhead.clear();
        h.captured = h.captured || e.entry.kind == EntryKind::Capture;
      }
    }
  }
  if (e.payer && e.payee) {
    movements_.insert_or_assign(seq, Movement{*e.payer, *e.payee, e.credited, 0});
  }
  if (e.refundOf != 0) {
    movements_.at(e.refundOf).refunded += e.credited;
  }
  if (e.entry.kind == EntryKind::Withdraw && e.caller && !e.legs.empty()) {
    // The debit is its first leg, on the caller's leaf as it is now, in the entry's period.
    const LegEffect& debit = e.legs.front();
    const Account& a = accounts_.at(debit.leaf.account);
    owed_.push_back(OwedPayout{seq, *e.caller, e.payoutAmount, e.payoutDestination, debit.authorization, a.publicKey,
                               a.leaf.ids(), a.leaf.salt(), debit.statement, entryHash, debit.leg.amountAfter});
  }
  if (e.caller && !e.entry.key.empty()) {
    keys_[e.caller->bytes()][e.entry.key] = {e.callHash, seq};
  }
  for (const auto& party : parties) {
    entriesOf_[party].push_back(seq);
  }
  headSeq_ = seq;
  headHash_ = entryHash;
}

} // namespace pp::bank::engine
