#ifndef PP_BANK_ENGINE_BANK_H
#define PP_BANK_ENGINE_BANK_H

#include "bank/engine/Book.h"
#include "bank/engine/Journal.h"

#include "common/ResultOrError.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

/**
 * The bank's calls (pp-specs contracts/bank CALLS): a request's JSON in, an answer's status and JSON out, over either
 * binding (the host carries them). It checks in CALLS' order, decides with the book, writes the effect to the journal,
 * applies it, and answers. One writer: the journal is this bank's alone.
 */
namespace pp::bank::engine {

/** What a bank says of itself beyond its book's terms (`describe`). */
struct BankConfig {
  /** This bank's transport PeerId, the audience its calls are signed for. */
  std::string audience;
  /** The receipt key: raw ML-DSA-65, the secret signs each leg's statement. */
  std::string receiptPublicKey;
  std::string receiptSecretKey;
  std::string network;
  /** The bond's ledger account number, 0 before phase 3. */
  uint64_t bond{0};
  uint64_t periodS{0};
  uint64_t deadlineS{0};
  uint64_t graceS{0};
  uint64_t leastDeposit{0};
  /** The bank's provider, or empty. */
  std::string provider;
};

/** An answer: the HTTP status (the same over Amp) and the JSON body. */
struct Answer {
  int status{200};
  std::string json;
};

/** How far a signed call's timestamp may be from the bank's clock. */
inline constexpr int64_t TIME_WINDOW_MS = 5 * 60 * 1000;

class Bank {
public:
  /** A bank over `journal`, its book rebuilt from it. */
  static ResultOrError<std::unique_ptr<Bank>, RoeErrorBase> open(BankConfig config, Book book,
                                                                 std::unique_ptr<Journal> journal);

  /** The call named `call` with this request body, at `nowMs`. */
  Answer handle(std::string_view call, std::string_view body, int64_t nowMs);
  /** Applies the releases signed ahead that are due at `nowMs` (the host calls it at each period's start); how many. */
  ResultOrError<size_t, RoeErrorBase> tick(int64_t nowMs);
  /**
   * Credits a deposit to an account's leaf: phase 3's ledger follower calls it once the deposit is final. In phase 2
   * only tests do: no host credits money the ledger hasn't paid into the vault.
   */
  ResultOrError<uint64_t, RoeErrorBase> deposit(const contract::AccountId& account, uint64_t number, uint64_t amount,
                                                int64_t nowMs);
  /**
   * A final deposit read from the vault, the next in order, accounted for (projects/ledger DESIGN § 2): credited up to
   * the cap to the account its reference names, the rest to return; journaled, with the deposit's record, before
   * anything is sent.
   */
  ResultOrError<DepositEffect, RoeErrorBase> depositSeen(const SeenDeposit& deposit, int64_t nowMs);
  /** Closes the first open period (Book::decideClose), journaled: the vault read at `readSlot` counts `due`. */
  ResultOrError<CloseEffect, RoeErrorBase> closePeriod(uint64_t due, uint64_t readSlot, int64_t nowMs);
  /** A record built, journaled before its first send (Book::decideRecord): its bytes are sent as they are until it
   * settles. */
  ResultOrError<RecordEffect, RoeErrorBase> recordBuilt(RecordKind kind, std::string object, std::string bytes,
                                                        int64_t untilSec);
  /** Withdrawal `seq` held by the vault as payout `payout`, journaled (Book::decideWithdrawn). */
  ResultOrError<WithdrawnEffect, RoeErrorBase> withdrawn(uint64_t seq, uint64_t payout);
  /** Journals the follower's step (projects/ledger DESIGN § 2, "Answers, step by step"). */
  ResultOrError<FollowedEffect, RoeErrorBase> followed(uint64_t height, std::string hash,
                                                       std::vector<uint64_t> challenges);
  /** Journals that the bank closes with period `last` (projects/ledger DESIGN § 2, "Closing, step by step"). */
  ResultOrError<ClosingEffect, RoeErrorBase> closing(uint64_t last, int64_t nowMs);
  /** Journals that challenge `account` is no longer open. */
  ResultOrError<ChallengeEndedEffect, RoeErrorBase> challengeEnded(uint64_t account);
  /** A pending record settled, journaled: in a block at `height`, or dead (Book::decideSettled). */
  ResultOrError<SettledEffect, RoeErrorBase> recordSettled(uint64_t id, SettledEffect::Outcome outcome,
                                                           uint64_t height);

  /** The audience its calls are signed for: the transport PeerId a host serves it under. */
  const std::string& audience() const { return config_.audience; }
  /** Raw ML-DSA-65: the key its receipts are signed with, the bond's one key. */
  const std::string& receiptPublicKey() const { return config_.receiptPublicKey; }
  const Book& book() const { return book_; }
  const Journal& journal() const { return *journal_; }

private:
  Bank(BankConfig config, Book book, std::unique_ptr<Journal> journal)
      : config_(std::move(config)), book_(std::move(book)), journal_(std::move(journal)) {}

  Answer describe() const;
  /** `anchors`: the series' kept commitments the bank's journal holds in a final block, newest first. */
  Answer anchors() const;
  Answer signedCall(contract::CallName name, std::string_view body, int64_t nowMs);
  Answer entryCall(const contract::SignedCall& call, int64_t nowMs);
  /** Signs each leg's statement with the receipt key. */
  ResultOrError<void, RoeErrorBase> sign(EntryEffect& effect) const;
  /** Signs the statements, writes the effect, applies it. */
  ResultOrError<void, RoeErrorBase> commit(EntryEffect& effect);
  Answer receipt(const EntryEffect& effect, const contract::AccountId& account) const;

  BankConfig config_;
  Book book_;
  std::unique_ptr<Journal> journal_;
};

/** `{ "error": code }`, and for `stale_debit` what to sign over. */
Answer refusalAnswer(const Refused& refused);

} // namespace pp::bank::engine

#endif
