#ifndef PP_BANK_HOST_LEDGER_LINK_H
#define PP_BANK_HOST_LEDGER_LINK_H

#include "bank/host/HostConfig.h"
#include "bank/host/LedgerClient.h"
#include "bank/host/Teller.h"

#include "bank/chain/Anchor.h"
#include "bank/chain/Answers.h"
#include "bank/chain/Binding.h"
#include "bank/chain/Closing.h"
#include "bank/chain/Payouts.h"
#include "bank/chain/RefusalWatch.h"
#include "bank/chain/Rent.h"
#include "bank/chain/Returns.h"

#include "common/Error.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pp::bank::host {

class BankNode;

/** What the link last saw: for `/status` and `/metrics`. */
struct LedgerState {
  /** The relay it reads from. */
  std::string relay;
  /**
   * Why the whole link stopped, for the operator: a doubt about the chain (projects/ledger DESIGN § 2, "Stop, don't
   * guess"); empty while it runs. A stop holds until a restart.
   */
  std::string stop;
  /**
   * The pieces stopped on a doubt of their own, and why (`deposits`, `returns`, `anchor`, `payouts`, `close`): each
   * holds until a restart, the other pieces stepping on.
   */
  std::map<std::string, std::string> stopped;
  /**
   * The pieces' records built again after the chain refused them by name to their window's end while the bank's check
   * passes them (projects/ledger DESIGN § 2, "A refusal is a node's word; the stop is the bank's"): an alarm the first
   * window, a stop (`stopped`) the second in a row; each listed until its record settles. The answers' and the rent's
   * are in their own alarms.
   */
  std::vector<std::string> disputes;
  /** Deposits in the vault not final yet, at the last read. */
  size_t pending{0};
  /** Reads that failed (the relay unreached, a reply refused), each tried again at the next step. */
  uint64_t readErrors{0};
  std::string lastError;
  /** The bank's ledger account, the series' owner, once read and its key checked; 0 before. */
  uint64_t ledgerAccount{0};
  /** What the records wait for (the series not made yet, a period not closed, a commitment); empty when nothing. */
  std::string waits;
  /** The bank's records not in a block yet: returns, commitments, withdrawals and payments, sent again each step. */
  size_t recordsPending{0};
  /** Sends the chain refused, and the last one's reason: an alarm (a fee the ledger account can't pay). */
  uint64_t refused{0};
  std::string lastRefusal;
  /**
   * The highest block final by the chain's rule under the checked tip, and the relay's word for it beside it: below,
   * the relay is behind or wrong (it moves nothing either way).
   */
  uint64_t finalized{0};
  uint64_t relayFinalized{0};
  /** The last final block the follower read, and the challenges of the bank's bond open. */
  uint64_t followed{0};
  size_t challengesOpen{0};
  /**
   * What the operator looks at now (projects/ledger DESIGN § 2, "Answers, step by step", 5): each challenge the bank
   * can't answer, or is running out of time on, and why. Empty when none.
   */
  std::vector<std::string> challengeAlarms;
  /**
   * The series', the bond's and the vault's rent, as far as each is paid and what its series needs (projects/ledger
   * DESIGN § 2, "Rent and fees ahead"); the ledger account's balance, which pays it and every record's fee; and what
   * the operator must see to (an account short, the ledger account running low). Empty before the first read.
   */
  std::vector<chain::RentStanding> rent;
  uint64_t ledgerBalance{0};
  std::vector<std::string> rentAlarms;
  /** The vault closed and the bond released after `setup close`: the bank is closed, paying only what the vault owes. */
  bool closed{false};
};

/**
 * Phase 3's link to the chain (projects/host DESIGN § 1, § 2): pp-ledger's client on the bank's mesh peer, its one
 * peer the operator's relay, under the checks of `ClientChainView`; the deposits' `Binding`, then, with the ledger key,
 * the `Answers`, the `Returns`, the `Anchor` and the `Payouts`, stepped on a thread of its own. Each step plans from the book and applies to it
 * through the teller, and reads the chain, builds and sends between, holding nothing, so a call never waits on the
 * relay.
 */
class LedgerLink {
public:
  /**
   * The client on `node`'s Amp, its peer `settings.relay`, block 0 checked against the pinned hash; the ledger key from
   * `ledgerSeed`; steps.
   */
  static Roe<std::unique_ptr<LedgerLink>> start(Teller& teller, BankNode& node, const LedgerSettings& settings,
                                                const std::string& ledgerSeed);
  /** Over `chain`, stepped by `step()` alone: tests. With no key it only reads the deposits. */
  LedgerLink(Teller& teller, chain::ChainView& chain, std::string relay = {}, std::optional<LedgerKey> key = {},
             uint64_t rentWeeks = 4);
  /** Stops: no step after it returns. */
  ~LedgerLink();
  LedgerLink(const LedgerLink&) = delete;
  LedgerLink& operator=(const LedgerLink&) = delete;

  /**
   * One step: plan, read, apply. Nothing once stopped. An exception inside it is a stop, its message the reason: the
   * stepper's timer ends with it, so /status says so rather than show a link that no longer steps.
   */
  LedgerState step();
  LedgerState state() const;

private:
  LedgerState stepOnce();
  /** The records' part of a step: what it found, folded into the state. */
  struct Records {
    /**
     * A doubt about the chain or the bank's ledger key (the follower's, a series another key owns, a record of the key
     * the bank did not make): the whole link stops.
     */
    std::string stop;
    /** Pieces stopped on a doubt of their own, and why. */
    std::vector<std::pair<std::string, std::string>> stops;
    /** Set once the records were read this step: the state's records part is replaced only then. */
    bool read{false};
    std::string waits;
    /** Each piece's failed read this step, tried again next step. */
    std::vector<std::string> failed;
    std::vector<chain::SendResult> sent;
    size_t pending{0};
    uint64_t followed{0};
    size_t challengesOpen{0};
    uint64_t finalized{0};
    uint64_t relayFinalized{0};
    std::vector<std::string> challengeAlarms;
    std::vector<std::string> disputes;
    /** Set once the rent was read. */
    std::optional<chain::RentRead> rent;
    bool closed{false};
  };
  /** The pieces' names, as `LedgerState::stopped` keys them. */
  static constexpr const char* PIECE_DEPOSITS = "deposits";
  static constexpr const char* PIECE_RETURNS = "returns";
  static constexpr const char* PIECE_ANCHOR = "anchor";
  static constexpr const char* PIECE_PAYOUTS = "payouts";
  static constexpr const char* PIECE_CLOSE = "close";

  /** The records' pieces, but those in `stopped`. */
  Records stepRecords(const std::map<std::string, std::string>& stopped);
  size_t pendingRecords();
  /** The returns' part: before the commitment, which counts them. */
  void stepReturns(Records& out, uint64_t finalized);
  /** The anchor's part: a closed period's commitment. */
  void stepAnchor(Records& out, uint64_t finalized);
  /** The payouts' part: each withdrawal once a commitment covers it. */
  void stepPayouts(Records& out, uint64_t finalized);
  /** The answers' part: first, as they have deadlines; what fails is tried again next step, the rest goes on. */
  void stepAnswers(Records& out, uint64_t finalized);
  /** The rent ahead's part: before the commitment, which the series takes only with its accounts' rent paid. */
  void stepRent(Records& out, uint64_t finalized);
  /** The close's part, once the bank is closing: last, and what it waits for is what the records wait for. */
  void stepClosing(Records& out, uint64_t finalized);
  /**
   * Before a piece's records go: those built again after the chain refused them by name are alarms, and a second in a
   * row stops `piece`, sending nothing (true). The first such is the stop's reason; every other is logged, also those
   * past it. The answers and the rent pass no piece: they never stop.
   */
  static bool disputed(chain::RefusalWatch& watch, const std::vector<engine::RecordEffect>& toSend, const char* piece,
                       Records& out);
  /** A piece's sends this step, `results[i]` the answer to `records[i]`: kept for its watch and the state. */
  static void sentBy(chain::RefusalWatch& watch, const std::vector<engine::RecordEffect>& records,
                     std::vector<chain::SendResult> results, Records& out);

  struct Stepper;

  Teller& teller_;
  /** The client parts when it made them (start); nothing over a chain handed in. */
  std::unique_ptr<LedgerClient> client_;
  chain::ChainView& chain_;
  std::unique_ptr<chain::Binding> binding_;
  std::optional<LedgerKey> key_;
  /** Made once the series' owner is read and its key is the bank's. */
  std::unique_ptr<chain::Returns> returns_;
  std::unique_ptr<chain::Anchor> anchor_;
  std::unique_ptr<chain::Payouts> payouts_;
  std::unique_ptr<chain::Answers> answers_;
  std::unique_ptr<chain::Rent> rent_;
  std::unique_ptr<chain::Closing> closing_;
  uint64_t rentWeeks_;
  /** The follower's position, ahead of the journaled one (`Answers::JOURNAL_EVERY`); none before its first step. */
  std::optional<chain::Position> followAt_;
  /** Each step's conclusions, journaled once final; only `stepRecords` touches them. */
  chain::UntilFinal returnsFinal_;
  chain::UntilFinal anchorFinal_;
  chain::UntilFinal payoutsFinal_;
  chain::UntilFinal answersFinal_;
  chain::UntilFinal rentFinal_;
  chain::UntilFinal closingFinal_;
  /** Each piece's refusals by name (memory only: a restart starts afresh); only `stepRecords` touches them. */
  chain::RefusalWatch returnsWatch_;
  chain::RefusalWatch anchorWatch_;
  chain::RefusalWatch payoutsWatch_;
  chain::RefusalWatch answersWatch_;
  /** A top-up is built again under a new id (it names its read's slot): by its account. */
  chain::RefusalWatch rentWatch_{
      [](const engine::RecordEffect& r) { return chain::rentAccountOf(r.object).value_or(r.id); }};
  chain::RefusalWatch closingWatch_;
  mutable std::mutex mutex_;
  LedgerState state_;
  /** Last, so it stops first. */
  std::unique_ptr<Stepper> stepper_;
};

} // namespace pp::bank::host

#endif
