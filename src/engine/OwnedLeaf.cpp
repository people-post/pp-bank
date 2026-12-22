#include "bank/engine/OwnedLeaf.h"

namespace pp::bank::engine {

namespace owned = ledger::program::owned;

OwnedLeaf::OwnedLeaf(owned::Ids ids, std::string state, uint64_t period)
    : ids_(std::move(ids)),
      state_(std::move(state)),
      period_(period),
      lastAuth_(owned::zeros()),
      content_(owned::zeros()) {
  key_ = ids_.keyFor(salt());
}

std::string OwnedLeaf::salt() const {
  return owned::saltOf(state_);
}

void OwnedLeaf::bringTo(uint64_t period) {
  if (period <= period_) {
    return;
  }
  state_ = owned::stateAfter(state_, period - period_);
  period_ = period;
  key_ = ids_.keyFor(salt());
  // `debited` is a running total along the chain, and `lastAuth` the authorization that brought it there: a later
  // leaf below an earlier one's `debited` or floor is a fault (pp-ledger PG033, PG041).
  creditedBefore_ = amount_ + debited_;
  credits_.clear();
}

contract::Leg OwnedLeaf::debitLeg(const ledger::program::Authorization& authorization) const {
  contract::Leg leg;
  leg.leafKey = key_;
  leg.delta = -static_cast<int64_t>(authorization.decrease);
  leg.amountAfter = amount_ - authorization.decrease;
  leg.debitedAfter = authorization.debitedAfter();
  leg.lastAuth = authorization.id();
  return leg;
}

contract::Leg OwnedLeaf::creditLeg(uint64_t amount) const {
  contract::Leg leg;
  leg.leafKey = key_;
  leg.delta = static_cast<int64_t>(amount);
  leg.amountAfter = amount_ + amount;
  leg.debitedAfter = debited_;
  leg.lastAuth = lastAuth_;
  return leg;
}

void OwnedLeaf::apply(const contract::Leg& leg, const std::string& entryHash, const std::string& creditId,
                      const std::string& authorization) {
  if (leg.delta > 0) {
    credits_.emplace_back(creditId, static_cast<uint64_t>(leg.delta));
  }
  if (leg.lastAuth != lastAuth_) {
    lastAuthorization_ = authorization;
    lastAuthSalt_ = authorization.empty() ? std::string() : salt();
  }
  amount_ = leg.amountAfter;
  debited_ = leg.debitedAfter;
  lastAuth_ = leg.lastAuth;
  content_ = entryHash;
}

bool OwnedLeaf::operator==(const OwnedLeaf& other) const {
  return ids_.encode() == other.ids_.encode() && state_ == other.state_ && period_ == other.period_ &&
         amount_ == other.amount_ && debited_ == other.debited_ && lastAuth_ == other.lastAuth_ &&
         lastAuthorization_ == other.lastAuthorization_ && lastAuthSalt_ == other.lastAuthSalt_ &&
         creditedBefore_ == other.creditedBefore_ && credits_ == other.credits_ && content_ == other.content_;
}

std::string OwnedLeaf::contentHash() const {
  auto list = owned::creditList(credits_);
  if (!list) {
    return {};
  }
  return owned::contentHash(debited_, lastAuth_, creditedBefore_, list->root().hash, content_);
}

} // namespace pp::bank::engine
