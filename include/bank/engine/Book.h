#ifndef PP_BANK_ENGINE_BOOK_H
#define PP_BANK_ENGINE_BOOK_H

#include "bank/contract/Account.h"
#include "bank/contract/Calls.h"
#include "bank/contract/Journal.h"
#include "bank/contract/Refusal.h"
#include "bank/engine/OwnedLeaf.h"
#include "bank/engine/Periods.h"
#include "bank/engine/Records.h"

#include "common/ResultOrError.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <optional>
#include <string>
#include <variant>
#include <vector>

/**
 * The bank's state and the rules of its calls (projects/engine DESIGN § 1): it decides a call, changing nothing, and
 * applies the effect it decided. Live calls, a replay and a standby all change it by `apply`.
 */
namespace pp::bank::engine {

/** What a bank states and keeps to (`describe`): limits are policy, not API. */
struct BookConfig {
  /** The series' ledger account number, which authorizations name. */
  uint64_t series{0};
  /** The vault's, which payouts name. */
  uint64_t vault{0};
  /** The fee each call that lowers a leaf takes; a call not named takes none. */
  std::map<contract::CallName, uint64_t> fees;
  /** No account's available money passes it. */
  uint64_t cap{0};
  /** The bank's own account, whose leaf takes the fees, and its leaf's chain state in `openPeriod`. */
  contract::AccountId bankAccount;
  std::string bankState;
  /** The period the bank's own leaf opens in. */
  uint64_t openPeriod{0};
  /** How many deposit references an account may hold open and unused (CALLS `deposit_ref`, `describe`'s). */
  uint64_t openRefs{4};
  /**
   * The longest a hold lives, in ms of the bank's clock (`describe` states it in slots, `hold_max_slots`): a hold's
   * `expiry_slot` further ahead of the clock's slot is refused when it is placed (pp-specs outside-time, rule 2b).
   */
  uint64_t holdMaxMs{30ULL * 86'400'000};
  /**
   * Bound to the ledger: a period closes only by a close effect, once its deposits are read (projects/ledger DESIGN
   * § 2); until then the book stays in it and calls that write an entry wait `busy`. Off before the binding: periods
   * follow the clock alone.
   */
  bool closesByChain{false};

  uint64_t feeOf(contract::CallName call) const;
};

/** Which leaf a leg changes. */
struct LeafRef {
  enum class Kind : uint8_t { Account = 1, Hold = 2, Bank = 3 };
  Kind kind{Kind::Account};
  /** Raw Account ID, for an account's leaf. */
  std::string account;
  /** The hold's `seq`, for a hold's leaf. */
  uint64_t hold{0};
  bool operator==(const LeafRef&) const = default;
};

/** One leg of an entry: the leaf, the leg, the credit's id (empty for a debit), and its signed leaf statement. */
struct LegEffect {
  LeafRef leaf;
  contract::Leg leg;
  std::string creditId;
  /** pp-ledger's encoded statement, signed by a receipt key; set by the bank once decided. */
  std::string statement;
  /** A debit's: the owner's authorization it applied, encoded as signed; empty for a credit. */
  std::string authorization;
  bool operator==(const LegEffect&) const = default;
};

/** An account opened: its key (raw ML-DSA-65), and its leaf's chain state in `period`. */
struct OpenEffect {
  contract::AccountId account;
  std::string publicKey;
  std::string state;
  uint64_t period{0};
  bool operator==(const OpenEffect&) const = default;
};

/** A hold as the book keeps it, beside its leaf. */
struct HoldTerms {
  contract::AccountId payer;
  contract::AccountId payee;
  uint64_t expirySlot{0};
  /** Its leaf's chain state in the period it opened in. */
  std::string state;
  /** The release signed ahead (an encoded authorization), empty for none or once dead; and the fee it carries. */
  std::string releaseAhead;
  uint64_t releaseFee{0};
  bool operator==(const HoldTerms&) const = default;
};

/** An entry the book decided: the entry, its legs, and what else it changes. */
struct EntryEffect {
  contract::Entry entry;
  /** The period the entry is in: every leaf it changes is brought to it first. */
  uint64_t period{0};
  std::vector<LegEffect> legs;
  /** The caller and the idempotency hash of its call, when a call made it. */
  std::optional<contract::AccountId> caller;
  std::string callHash;
  /** `hold`: the hold opened, named by this entry's `seq`. */
  std::optional<HoldTerms> newHold;
  /** `move`: the account's fresh leaf's chain state in `period`; the first leg lowers the old leaf. */
  std::optional<std::string> moveState;
  /** A movement a `refund` may name: who paid, who gained, how much. */
  std::optional<contract::AccountId> payer;
  std::optional<contract::AccountId> payee;
  uint64_t credited{0};
  /** `refund`: the original movement's `seq`. */
  uint64_t refundOf{0};
  /** `withdraw`: what is owed out of the vault, and where. */
  uint64_t payoutAmount{0};
  uint64_t payoutDestination{0};
  bool operator==(const EntryEffect&) const = default;
};

/** A ledger record the bank sends, journaled before its first send (Records.h). */
struct RecordEffect {
  RecordKind kind{RecordKind::Commit};
  /** What it is for: its id's input. */
  std::string object;
  /** recordId(kind, object). */
  uint64_t id{0};
  /** The signed record, as sent every time until it settles. */
  std::string bytes;
  /** Its window's end (Unix seconds): past it, without it in a block, it is dead. */
  int64_t untilSec{0};

  bool operator==(const RecordEffect&) const = default;
};

/** A record settled: in a block at `height`, or dead, its window past without it. */
struct SettledEffect {
  enum class Outcome : uint8_t {
    Included = 1,
    Dead = 2,
  };
  uint64_t id{0};
  Outcome outcome{Outcome::Included};
  uint64_t height{0};

  bool operator==(const SettledEffect&) const = default;
};

/** A deposit reference handed out, with its account and the nonce it opens with (CALLS `deposit_ref`). */
struct RefEffect {
  contract::AccountId account;
  std::string nonce;
  /** `depositReference(account, nonce)`. */
  std::string reference;

  bool operator==(const RefEffect&) const = default;
};

/** A final deposit the bank read from the vault (projects/ledger DESIGN § 1, `Deposits`). */
struct SeenDeposit {
  /** The vault's number for it: the bank takes them in order. */
  uint64_t number{0};
  uint64_t sender{0};
  uint64_t slot{0};
  /** 32 bytes: the reference it was paid in under. */
  std::string reference;
  /** Its `left` when first read final: what the bank accounts for. */
  uint64_t amount{0};

  bool operator==(const SeenDeposit&) const = default;
};

/**
 * A final deposit accounted for (DESIGN § 2): credited up to the cap to the account its reference names, the rest
 * returned; all returned when the reference is none of the bank's or its account is gone. What is credited and what
 * is returned add up to the deposit; the return's `keep` is what was credited (PG050).
 */
struct DepositEffect {
  SeenDeposit deposit;
  /** The account its reference names, while open. */
  std::optional<contract::AccountId> account;
  uint64_t credited{0};
  /** The entry that credits it, when `credited` is above 0. */
  std::optional<EntryEffect> credit;

  uint64_t returned() const { return deposit.amount - credited; }
  bool operator==(const DepositEffect&) const = default;
};

/**
 * Period `period` closed (projects/ledger DESIGN § 2): its deposits were read from a vault proven at or after its start,
 * and every one due before it (`vault::dueBefore`) is accounted for. Its commitment counts `deposits`, every deposit
 * the bank had accounted for then.
 */
struct CloseEffect {
  uint64_t period{0};
  uint64_t deposits{0};

  bool operator==(const CloseEffect&) const = default;
};

/**
 * A closed period as its tree takes it (projects/ledger DESIGN § 2, "The anchor, step by step"): every leaf open at its
 * end, brought to it, and the last statement sequence it covers. Taken when the book closes it, before any entry of
 * the next.
 */
struct ClosedPeriod {
  /** One receipt statement of the period: its tree leaf is the ledger's statement leaf, amount none (FORMATS § 6). */
  struct Statement {
    uint64_t sequence{0};
    std::string contentHash;

    bool operator==(const Statement&) const = default;
  };

  uint64_t period{0};
  /** The last receipt statement's sequence (`seq · 16 + i`) it covers: the one before's when it signed none. */
  uint64_t lastSequence{0};
  /** By key. */
  std::vector<OwnedLeaf> leaves;
  /** Every statement signed since the period before's close, by sequence. */
  std::vector<Statement> statements;
  /** Not empty when a leaf had moved past the period at its close: no tree can be built, a stop. */
  std::string fault;
  /** Its tree's root, total and depth (PeriodTree), taken once at the close; none when no tree builds. */
  struct Root {
    std::string hash;
    uint64_t total{0};
    uint8_t depth{0};

    bool operator==(const Root&) const = default;
  };
  std::optional<Root> root;
};

/** A deposit's return the bank owes (projects/ledger DESIGN § 2): down to `keep`, what it credited (PG050). */
struct OwedReturn {
  uint64_t deposit{0};
  uint64_t keep{0};

  bool operator==(const OwedReturn&) const = default;
};

/**
 * The vault holds withdrawal `seq`'s payout as its number `payout` (projects/ledger DESIGN § 2, "Payouts, step by
 * step"): whoever sent its `withdraw`, the book owes it no more.
 */
struct WithdrawnEffect {
  uint64_t seq{0};
  uint64_t payout{0};

  bool operator==(const WithdrawnEffect&) const = default;
};

/**
 * The follower read the final blocks up to `height` (`hash`): the challenges the series' bond opened in them
 * (projects/ledger DESIGN § 2, "Answers, step by step"). The book holds each until it ends.
 */
struct FollowedEffect {
  uint64_t height{0};
  std::string hash;
  std::vector<uint64_t> challenges;

  bool operator==(const FollowedEffect&) const = default;
};

/** Challenge `account` is no longer open: answered, or settled after a slash. */
struct ChallengeEndedEffect {
  uint64_t account{0};

  bool operator==(const ChallengeEndedEffect&) const = default;
};

/**
 * The bank closes with period `last` (projects/ledger DESIGN § 2, "Closing, step by step"): from now no new account,
 * reference or deposit credited; after `last`, no entry; `last`'s commitment is the final one.
 */
struct ClosingEffect {
  uint64_t last{0};

  bool operator==(const ClosingEffect&) const = default;
};

using Effect = std::variant<OpenEffect, EntryEffect, RecordEffect, SettledEffect, RefEffect, DepositEffect, CloseEffect,
                            WithdrawnEffect, FollowedEffect, ChallengeEndedEffect, ClosingEffect>;

/** A deposit reference the bank keeps: only its account can open it, so a deposit is credited by it. */
struct DepositRef {
  contract::AccountId account;
  std::string nonce;
  /** A deposit was credited under it: it no longer counts as open. */
  bool used{false};
};

/** What `deposit_ref` answers: a reference and the nonce it opens with, and the reference to keep, if a new one. */
struct RefChoice {
  std::string reference;
  std::string nonce;
  std::optional<RefEffect> keep;
};

/** A refusal, and for `stale_debit` what to sign over: the period, the leaf's amount, `debited` and `lastAuth` now. */
struct Refused : RoeErrorBase {
  Refused() : RoeErrorBase(std::string()) {}
  Refused(contract::Refusal refusal, std::string detail) : RoeErrorBase(std::move(detail)), code(refusal) {}

  contract::Refusal code{contract::Refusal::InvalidRequest};
  uint64_t period{0};
  uint64_t amount{0};
  uint64_t debited{0};
  std::string lastAuth;
  /** `busy`: when to try again, in seconds; 0: not said. */
  uint64_t retryAfterS{0};
};

struct Account {
  std::string publicKey;
  /** What `open` gave, so an `open` again is answered the same. */
  std::string openState;
  uint64_t openPeriod{0};
  OwnedLeaf leaf;
};

struct Hold {
  HoldTerms terms;
  OwnedLeaf leaf;
  bool captured{false};
};

/** A movement to an account, and what its refunds have given back so far. */
struct Movement {
  contract::AccountId payer;
  contract::AccountId payee;
  uint64_t credited{0};
  uint64_t refunded{0};
};

/**
 * A withdrawal the bank owes out of the vault, until the vault holds its payout (projects/ledger DESIGN § 2, "Payouts,
 * step by step"); with what the vault's `withdraw` proves it by.
 */
struct OwedPayout {
  uint64_t seq{0};
  contract::AccountId account;
  uint64_t amount{0};
  uint64_t destination{0};
  /** The debit leg's authorization as signed: empty for a withdrawal journaled before the bank kept it. */
  std::string authorization;
  /** The account's key, and its leaf's ids and salt in the debit's period: they rebuild the leaf's key. */
  std::string publicKey;
  ledger::program::owned::Ids ids;
  std::string salt;
  /** The debit leg's statement, its entry's hash (the statement's `other`) and the leaf's amount after. */
  std::string statement;
  std::string entryHash;
  uint64_t leafAmount{0};
};

/** Balances (pp-specs programs/bank DESIGN § 3.2). */
struct Balances {
  uint64_t available{0};
  uint64_t held{0};
  uint64_t pending{0};
  uint64_t period{0};
};

class Book {
public:
  Book(BookConfig config, Periods periods);

  const BookConfig& config() const { return config_; }
  const Periods& periods() const { return periods_; }
  /** How many periods the series keeps its commitments for: its terms' `kept`, or the most a series keeps for none. */
  uint64_t kept() const;

  // Reads.
  const Account* account(const contract::AccountId& id) const;
  const Hold* hold(uint64_t seq) const;
  const OwnedLeaf& bankLeaf() const { return bankLeaf_; }
  const Movement* movement(uint64_t seq) const;
  const std::vector<OwedPayout>& owedPayouts() const { return owed_; }
  /** The last final block the follower read; none before its first step. */
  const std::optional<std::pair<uint64_t, std::string>>& followed() const { return followed_; }
  /** The challenges of the bank's bond still open, by account. */
  const std::set<uint64_t>& challenges() const { return challenges_; }
  /** The period the bank closes with, once closing. */
  const std::optional<uint64_t>& closing() const { return closing_; }
  /** Withdrawal `seq` → the vault's payout number, once the vault holds it. */
  const std::map<uint64_t, uint64_t>& withdrawn() const { return withdrawn_; }
  /** The journal's last `seq` (0 before the first) and its hash (zeros before the first). */
  uint64_t headSeq() const { return headSeq_; }
  const std::string& headHash() const { return headHash_; }
  /** The deposit reference `reference` handed out, or nothing. */
  const DepositRef* depositRef(const std::string& reference) const;
  /**
   * The period the book writes in at `nowMs`: the clock's, held at the first period not closed while it closes by the
   * chain. None before the series' first.
   */
  std::optional<uint64_t> bookPeriod(int64_t nowMs) const;
  /** `holdMaxMs` in whole slots, at least 1: how far past the clock's slot a new hold's expiry may be. */
  uint64_t holdMaxSlots() const;
  /** The clock is past a period the book has not closed: calls that write an entry wait. */
  bool overdue(int64_t nowMs) const;
  /** The first period not closed (by the chain). */
  uint64_t firstOpen() const { return lastClosed_ ? *lastClosed_ + 1 : config_.openPeriod; }
  /** The deposits period `period`'s commitment counts, once closed. */
  std::optional<uint64_t> closedDeposits(uint64_t period) const;
  /** The next deposit number the vault's deposits are read from. */
  uint64_t depositsFrom() const { return depositsFrom_; }
  /** Deposit `number` as the bank accounted for it, or nothing. */
  const DepositEffect* deposit(uint64_t number) const;
  /**
   * Closed period `period` as its tree takes it; none when not closed, or no longer kept (1024 back). Never changed
   * once taken: the anchor builds its tree holding no lock.
   */
  std::shared_ptr<const ClosedPeriod> closedPeriod(uint64_t period) const;
  /** The last period closed, if any. */
  std::optional<uint64_t> lastClosed() const { return lastClosed_; }
  /** Deposit number → the height its return's record was included at. */
  const std::map<uint64_t, uint64_t>& returnsIncluded() const { return returnsIncluded_; }
  /** The returns owed whose record is not in a block, by deposit number. */
  std::vector<OwedReturn> returnsOwed() const;
  /** The records sent and not yet settled, by id. */
  const std::map<uint64_t, RecordEffect>& pendingRecords() const { return pending_; }
  /** The height the record of `id` was included at, or nothing. */
  std::optional<uint64_t> includedAt(uint64_t id) const;
  /** The `seq`s of the entries an account is party to, oldest first. */
  std::vector<uint64_t> entriesOf(const contract::AccountId& id) const;
  /** The account's balances as of `period` (leaves read as brought to it). */
  Balances balances(const contract::AccountId& id, uint64_t period) const;

  /**
   * An idempotency key seen before (BA004): the entry it made when `callHash` is the same, `key_reused` when not,
   * nothing for a new key.
   */
  std::optional<ResultOrError<uint64_t, Refused>> repeatOf(const contract::AccountId& id, std::string_view key,
                                                           std::string_view callHash) const;
  /** `H` of the call's name and its own fields: what an idempotency key binds. */
  static std::string callHash(const contract::SignedCall& call);

  // Deciding: nothing changes.
  /**
   * An `open` (its envelope checked): the account and its leaf in the current period, or `key_reused` for another
   * state with the same key, `state_reused` for a state that gives a key the bank has. An `open` again with the same
   * key and state decides the same effect, which `apply` takes as already done.
   */
  ResultOrError<OpenEffect, Refused> decideOpen(const contract::SignedCall& call, uint64_t period) const;
  /**
   * A call that lowers a leaf (its envelope checked, its account known and its key new): the entry, or the refusal of
   * the call's own rules (CALLS § Calls that lower a leaf).
   */
  ResultOrError<EntryEffect, Refused> decideEntry(const contract::SignedCall& call, int64_t nowMs) const;
  /**
   * Closes the first open period, its end past at `nowMs`, once the vault was read at `readSlot`, at or after its start,
   * and the `due` deposits `vault::dueBefore` counts for it are all accounted for.
   */
  ResultOrError<CloseEffect, Refused> decideClose(uint64_t due, uint64_t readSlot, int64_t nowMs) const;
  /** A final deposit read from the vault, the next in order: credited up to the cap, the rest returned. */
  ResultOrError<DepositEffect, Refused> decideSeen(const SeenDeposit& deposit, int64_t nowMs) const;
  /** A deposit credited to an account's leaf (phase 3's follower; tests in phase 2). */
  ResultOrError<EntryEffect, Refused> decideDeposit(const contract::AccountId& id, uint64_t number, uint64_t amount,
                                                    int64_t nowMs) const;
  /**
   * The release signed ahead of hold `seq`, when it is due at `nowMs`: in the first period that starts after its
   * expiry, nothing captured and nothing else on its leaf in that period.
   */
  std::optional<EntryEffect> dueRelease(uint64_t seq, int64_t nowMs) const;
  /** The holds with a release signed ahead still alive. */
  std::vector<uint64_t> holdsWithReleaseAhead() const;
  /**
   * `deposit_ref` for `nonce` (CALLS): the reference it gave before, a new one to keep while the account holds fewer
   * than `openRefs` open, else the account's oldest open one with its own nonce.
   */
  RefChoice decideRef(const contract::AccountId& id, const std::string& nonce) const;
  /**
   * A record to send for `kind` and `object`: refused while one with its id is pending, or once one is in a block
   * (its thing is done); after a dead one, a new one may go.
   */
  ResultOrError<RecordEffect, RoeErrorBase> decideRecord(RecordKind kind, std::string object, std::string bytes,
                                                         int64_t untilSec) const;
  /** Record `id`, pending, settled. */
  /** Withdrawal `seq`, owed, held by the vault as payout `payout`. */
  ResultOrError<WithdrawnEffect, RoeErrorBase> decideWithdrawn(uint64_t seq, uint64_t payout) const;
  /** The follower's step from the position the book holds to `height`; refused unless it moves on. */
  ResultOrError<FollowedEffect, RoeErrorBase> decideFollowed(uint64_t height, std::string hash,
                                                             std::vector<uint64_t> challenges) const;
  ResultOrError<ChallengeEndedEffect, RoeErrorBase> decideChallengeEnded(uint64_t account) const;
  /**
   * Closing with period `last`: not before the period open at `nowMs`, and once only (the same again is the same
   * effect). Refused for a bank bound to no ledger: it has no final commitment to make.
   */
  ResultOrError<ClosingEffect, RoeErrorBase> decideClosing(uint64_t last, int64_t nowMs) const;
  ResultOrError<SettledEffect, RoeErrorBase> decideSettled(uint64_t id, SettledEffect::Outcome outcome,
                                                           uint64_t height) const;

  // Applying.
  /** Takes an effect this book (or the one it replicates) decided, in journal order. */
  void apply(const Effect& effect);

private:
  /** The leaf a leg names, brought to `period`, for deciding. */
  OwnedLeaf leafAt(const LeafRef& ref, uint64_t period) const;
  OwnedLeaf& leafOf(const LeafRef& ref);
  const OwnedLeaf& leafOf(const LeafRef& ref) const;
  bool keyTaken(const ledger::program::owned::Ids& ids, const std::string& state, uint64_t period) const;
  /** The first period that starts after `slot`. */
  std::optional<uint64_t> firstPeriodAfter(uint64_t slot) const;
  contract::Entry nextEntry(contract::EntryKind kind, std::string key, std::string reference, int64_t nowMs) const;
  void finish(EntryEffect& effect) const;
  /** Period `p`'s leaves as they are at its close. */
  ClosedPeriod takePeriod(uint64_t p) const;

  BookConfig config_;
  Periods periods_;
  std::map<std::string, Account> accounts_;
  std::map<uint64_t, Hold> holds_;
  OwnedLeaf bankLeaf_;
  /** Leaves an account moved away from, kept to the end of the period they were left in. */
  std::vector<OwnedLeaf> retired_;
  std::map<uint64_t, Movement> movements_;
  std::vector<OwedPayout> owed_;
  std::map<uint64_t, uint64_t> withdrawn_;
  /** Raw Account ID → (key → (call hash, seq)). */
  std::map<std::string, std::map<std::string, std::pair<std::string, uint64_t>>> keys_;
  std::map<std::string, std::vector<uint64_t>> entriesOf_;
  uint64_t headSeq_{0};
  std::string headHash_;
  /** The statements signed since the last close, and the last statement's sequence. */
  std::vector<ClosedPeriod::Statement> statements_;
  uint64_t lastStatement_{0};
  std::optional<std::pair<uint64_t, std::string>> followed_;
  std::set<uint64_t> challenges_;
  std::optional<uint64_t> closing_;
  std::map<std::string, DepositRef> refs_;
  /** Raw Account ID → its references, in the order handed out. */
  std::map<std::string, std::vector<std::string>> refsOf_;
  uint64_t depositsFrom_{0};
  std::optional<uint64_t> lastClosed_;
  std::map<uint64_t, uint64_t> closed_;
  std::map<uint64_t, DepositEffect> deposits_;
  std::map<uint64_t, RecordEffect> pending_;
  /** Record id → the height it was included at. */
  std::map<uint64_t, uint64_t> included_;
  /** The deposits with something to return whose return is not in a block. */
  std::set<uint64_t> owedReturns_;
  std::map<uint64_t, uint64_t> returnsIncluded_;
  /** The closed periods' trees' leaves, the newest 1024. */
  std::map<uint64_t, std::shared_ptr<const ClosedPeriod>> closedPeriods_;
};

} // namespace pp::bank::engine

#endif
