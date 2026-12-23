#ifndef PP_BANK_CHAIN_ANSWERS_H
#define PP_BANK_CHAIN_ANSWERS_H

#include "bank/chain/ChainView.h"
#include "bank/chain/Follower.h"
#include "bank/chain/Records.h"

#include "bank/engine/Bank.h"

#include "ledger/program/Bond.h"
#include "ledger/program/Challenge.h"
#include "ledger/program/Series.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace pp::bank::chain {

/** One challenge the book holds open, as the chain proves it. */
struct ChallengeRead {
  uint64_t account{0};
  ProvenAccount proven;
  /** None when the account is gone: it ended. */
  std::optional<ledger::ProgramAccount> program;
  ledger::program::challenge::Terms terms;
  ledger::program::challenge::Status status{ledger::program::challenge::Status::Open};
  /** Why it doesn't read as a challenge (a library older than the chain?): raised, not answered. Empty when it does. */
  std::string unreadable;
};

/** The bond, its series and the book's open challenges as the chain proves them, read holding nothing. */
struct AnswersRead {
  RecordRules rules;
  /** The newest block a challenge was proven at: what the plan concludes is journaled once it is final. */
  ReadAt at;
  /** The bond's block's slot, and when it starts: the deadlines and the answers' windows are measured against them. */
  uint64_t slot{0};
  int64_t blockStartS{0};
  uint64_t series{0};
  ledger::program::series::Terms seriesTerms;
  /** None: the series has no bond, and nothing to answer. */
  uint64_t bond{0};
  ledger::program::bond::Terms bondTerms;
  /** The bond and its series as a program reads them: the answer's own check runs the chain's code over them. */
  ledger::program::AccountView bondView;
  ledger::program::AccountView seriesView;
  /** The network the answer is checked under, and its answer window in slots (the longer, with a change pending). */
  ledger::program::Network network;
  uint64_t answerWindowSlots{0};
  std::vector<ChallengeRead> challenges;
};

/** An open challenge to answer, and what the book holds to answer it with. */
struct AnswerTask {
  uint64_t challenge{0};
  /** The closed period of the commitment it copied. */
  std::shared_ptr<const engine::ClosedPeriod> period;
  /** The keys (raw ML-DSA-65) of the accounts the leaf it names belongs to, by raw Account ID. */
  std::map<std::string, std::string> keys;
};

/** What the operator is told of a challenge, at once: one the bank can't answer, or one running out of time. */
struct ChallengeAlarm {
  uint64_t challenge{0};
  std::string why;

  bool operator==(const ChallengeAlarm&) const = default;
};

/** What the book says to do with what was read, taken under the bank's lock. */
struct AnswersPlan {
  /** Pending answers whose challenge ended, or dead past their window. */
  std::vector<Settle> settle;
  /** Challenges no longer open. */
  std::vector<uint64_t> ended;
  std::vector<AnswerTask> answer;
  std::vector<ChallengeAlarm> alarms;
};

/** An answer built: its challenge and its signed record. */
struct AnswerBuilt {
  uint64_t challenge{0};
  BuiltRecord record;
};

/** The answers built from a plan, holding nothing, and the challenges the bank can't answer, with why. */
struct AnswersBuilt {
  std::vector<AnswerBuilt> answers;
  std::vector<ChallengeAlarm> cannot;
};

/**
 * The answers (projects/ledger DESIGN § 2, "Answers, step by step"): the follower picks out the challenges the series'
 * bond opens in the final blocks, journaled with the position it read to; a step reads them proven holding nothing,
 * plans from the book under the bank's lock, builds each answer from the closed period of the commitment it copied and
 * checks it by the chain's own program, holding nothing again, then settles and journals through the bank and sends
 * every pending answer, the same bytes. What it can't answer it raises at once.
 */
class Answers {
public:
  /** At most this many blocks a follower step. */
  constexpr static size_t FOLLOW_BLOCKS = 256;
  /**
   * The follower's position is journaled with each challenge it finds, else once it is this many blocks past the
   * journaled one: in between it runs in memory, and a restart reads again at most these, none holding a challenge.
   */
  constexpr static uint64_t JOURNAL_EVERY = 4096;

  Answers(ChainView& chain, uint64_t series, LedgerSigner signer, std::string genesisHash);

  /**
   * One follower step after `at` (none: block 0, the genesis hash); nothing read while the series has no bond. The
   * caller journals it (`Bank::followed`) as `JOURNAL_EVERY` says.
   */
  Roe<FollowStep> follow(const std::optional<Position>& at, size_t limit = FOLLOW_BLOCKS);

  /** The bond, its series and each of `open` (the book's open challenges), proven. */
  Roe<AnswersRead> read(const std::set<uint64_t>& open);
  static AnswersPlan plan(const engine::Book& book, const AnswersRead& read);
  AnswersBuilt build(const AnswersRead& read, const AnswersPlan& plan, int64_t nowS) const;
  /** Settles, ends and journals; the pending answers to send after. */
  static Roe<std::vector<engine::RecordEffect>> apply(engine::Bank& bank, const AnswersPlan& plan,
                                                      const AnswersBuilt& built);
  /** Sends `records` as they are. */
  std::vector<SendResult> send(const std::vector<engine::RecordEffect>& records);

private:
  /** The series' bond, once read: none before, or while it has none. */
  Roe<uint64_t> bondOf();

  ChainView& chain_;
  uint64_t series_;
  LedgerSigner signer_;
  std::string genesisHash_;
  uint64_t bond_{0};
};

/**
 * The answer to `c` from the closed period `task` holds (DESIGN § 2, "Answers, step by step", 2-4), checked by the
 * chain's own `answer` as `read` shows the chain at `read.slot`, the bank's ledger account its caller; or why the bank
 * can't answer it.
 */
Roe<ledger::program::challenge::Answer> answerOf(const AnswersRead& read, const ChallengeRead& c,
                                                 const AnswerTask& task, uint64_t caller);

} // namespace pp::bank::chain

#endif
