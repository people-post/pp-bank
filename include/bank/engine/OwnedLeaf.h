#ifndef PP_BANK_ENGINE_OWNED_LEAF_H
#define PP_BANK_ENGINE_OWNED_LEAF_H

#include "bank/contract/Journal.h"

#include "ledger/program/Owner.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

/**
 * One owned leaf across periods (pp-specs contracts/bank FORMATS § 6; pp-ledger PG033, PG039, PG041): an account's
 * claimable leaf or a hold's. In each period it has the key its chain state gives; brought to a later period it keeps
 * its amount, `debited` (a running total along the chain) and `lastAuth`, and starts the period with no credits,
 * `creditedBefore` its `amount + debited`.
 */
namespace pp::bank::engine {

class OwnedLeaf {
public:
  /** A credit in the period's list: its id and the amount. */
  using Credit = std::pair<std::string, uint64_t>;

  /** Opened in `period` under chain state `state` (32 bytes), empty. */
  OwnedLeaf(ledger::program::owned::Ids ids, std::string state, uint64_t period);

  const ledger::program::owned::Ids& ids() const { return ids_; }
  uint64_t period() const { return period_; }
  /** The chain state in `period()`. */
  const std::string& state() const { return state_; }
  std::string salt() const;
  /** The leaf's key in `period()`. */
  const std::string& key() const { return key_; }

  uint64_t amount() const { return amount_; }
  /** Lowered so far, in all periods of its chain. */
  uint64_t debited() const { return debited_; }
  /** The authorization applied last, in this or an earlier period of its chain; zeros for none. */
  const std::string& lastAuth() const { return lastAuth_; }
  /**
   * The authorization applied last, encoded as signed, and the salt of the leaf it named (its key in the period it was
   * applied in): the owner's say a challenge's answer carries once `debited` passed a statement's (pp-ledger PG033).
   * Empty for none.
   */
  const std::string& lastAuthorization() const { return lastAuthorization_; }
  const std::string& lastAuthSalt() const { return lastAuthSalt_; }
  /** `amount + debited` before the period's credits. */
  uint64_t creditedBefore() const { return creditedBefore_; }
  const std::vector<Credit>& credits() const { return credits_; }
  /** The `entry_hash` of the leaf's last entry, zeros for none. */
  const std::string& content() const { return content_; }

  /** Moves to `period` (not before `period()`): the chain state steps on, the amount stays. */
  void bringTo(uint64_t period);

  /**
   * The leg of lowering it by `authorization` (decrease within the amount, `prevDebited` its `debited`): the caller
   * checks; this computes.
   */
  contract::Leg debitLeg(const ledger::program::Authorization& authorization) const;
  /** The leg of crediting `amount`, which stays within 2^63 - 1. */
  contract::Leg creditLeg(uint64_t amount) const;

  /**
   * Takes a leg of its key's, the entry it is in, for a credit the credit's id, and for a debit the authorization it
   * applied, encoded as signed.
   */
  void apply(const contract::Leg& leg, const std::string& entryHash, const std::string& creditId,
             const std::string& authorization = {});

  /** The `contentHash` its tree leaf has now (FORMATS § 6); empty if its credits make no list (one id twice). */
  std::string contentHash() const;

  bool operator==(const OwnedLeaf& other) const;

private:
  ledger::program::owned::Ids ids_;
  std::string state_;
  uint64_t period_{0};
  std::string key_;
  uint64_t amount_{0};
  uint64_t debited_{0};
  std::string lastAuth_;
  std::string lastAuthorization_;
  std::string lastAuthSalt_;
  uint64_t creditedBefore_{0};
  std::vector<Credit> credits_;
  std::string content_;
};

} // namespace pp::bank::engine

#endif
