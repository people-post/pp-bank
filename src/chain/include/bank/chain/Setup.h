#ifndef PP_BANK_CHAIN_SETUP_H
#define PP_BANK_CHAIN_SETUP_H

#include "bank/chain/ChainView.h"
#include "bank/chain/Records.h"

#include "bank/engine/Bank.h"
#include "bank/engine/Book.h"

#include "ledger/operation/Operation.h"
#include "ledger/program/Bond.h"
#include "ledger/program/Series.h"
#include "ledger/program/Vault.h"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

/**
 * The setup (projects/ledger DESIGN § 2, "Setup, step by step"): the series, the vault and the bond made from the
 * bank's ledger account, in that order, each once the one before it is in a final block. Each is checked first as the
 * chain checks a new program account (the program on, the id, where its balances go) and by pp-ledger's own
 * `checkCreate` under every config in force, so a record the chain would refuse is never sent, and funded with its
 * rent through what its series needs and `rentWeeks` beyond. One made is the bank's when it is what the configuration
 * names; what the configuration leaves to the network is the chain's, read back, never made again from today's config.
 */
namespace pp::bank::chain {

/** The domain of the statements the bank's series commits. */
inline constexpr std::string_view SERIES_DOMAIN = "pp-bank:balance";

/** What the setup makes, from the configuration and the bank's keys; a 0 (none) takes the network's bound. */
struct SetupTerms {
  uint64_t ledgerAccount{0};
  uint64_t series{0};
  uint64_t vault{0};
  uint64_t bond{0};
  /** The series' periods, in slots, and how many commitments it keeps. */
  uint64_t startSlot{0};
  uint64_t periodSlots{0};
  uint64_t deadlineSlots{0};
  uint64_t graceSlots{0};
  uint32_t kept{0};
  /** The slot scale the book places its clock on: the chain's, or the setup stops. */
  engine::SlotClock clock;
  /** A day late's cost, in parts in 10 000 of the stake. */
  uint32_t lateFee{0};
  /** The vault's least deposit and rings. */
  uint64_t leastDeposit{0};
  uint32_t depositsKept{0};
  uint32_t payoutsKept{0};
  /** Raw ML-DSA-65: the receipt key, the bond's one key. */
  std::string receiptKey;
  uint64_t stake{0};
  uint64_t checkWindowSlots{0};
  uint64_t releaseDelaySlots{0};
  std::optional<uint32_t> proverShare;
  uint32_t rentPeriods{0};
  uint64_t rentWeeks{0};
};

/** The three accounts' terms as the setup makes them under the configs in force: the network's bounds filled in. */
struct SetupMade {
  ledger::program::series::Terms series;
  ledger::program::vault::Terms vault;
  ledger::program::bond::Terms bond;
};

/**
 * `terms` under `rules`' configs: each 0 the larger least any config asks (the smaller most, for the prover's share),
 * the bond's timely periods as many as any needs. With `madeSeries`, the series as the chain has it: the vault and
 * the bond are made for it, whatever today's configs would make it with. Refused where finality leaves a series still
 * to make no room (DESIGN § 2, "The terms leave room for finality") or where a config sets no parameters for a
 * program.
 */
Roe<SetupMade> setupMade(const SetupTerms& terms, const RecordRules& rules,
                         const ledger::program::series::Terms* madeSeries = nullptr);

/** What the book says of the setup's records, taken from it. */
struct SetupPlan {
  /** The setup records pending, by the account each makes. */
  std::map<uint64_t, engine::RecordEffect> pending;
  /** The accounts whose setup record is in a final block. */
  std::set<uint64_t> made;
  /** Whether the follower has a position journaled. */
  bool followed{false};
};

/** An account's record built: journaled before its first send. */
struct BuiltSetup {
  uint64_t account{0};
  BuiltRecord record;
};

/** What a read of the chain found, and the record built from it, if any: no bank held. */
struct SetupRead {
  /** The block the accounts were read at: `settle` is journaled once it is final (`UntilFinal`). */
  ReadAt at;
  std::vector<Settle> settle;
  std::optional<BuiltSetup> built;
  /** Before the bond's first send: the final block the follower starts after, as the bond can only be later. */
  std::optional<ReadAt> followFrom;
  /** All three made and in a final block. */
  bool done{false};
  /** What it waits for (the operator's top-up, a block, finality); empty when nothing. */
  std::string waits;
  /** Why it can't go on until the operator changes something; empty when it can. */
  std::string stop;
};

class Setup {
public:
  Setup(ChainView& chain, SetupTerms terms, LedgerSigner signer, std::string genesisHash);

  SetupPlan plan(const engine::Book& book) const;
  /** The chain read for `plan`, and the next account's record built when its turn has come, at the bank's `nowS`. */
  Roe<SetupRead> read(const SetupPlan& plan, int64_t nowS);
  /** Journals what `read` found (its settlements already final); the records to send after. */
  static Roe<std::vector<engine::RecordEffect>> apply(engine::Bank& bank, const SetupRead& read);
  /** Sends `records` as they are. */
  std::vector<SendResult> send(const std::vector<engine::RecordEffect>& records);

private:
  ChainView& chain_;
  SetupTerms terms_;
  LedgerSigner signer_;
  std::string genesisHash_;
};

} // namespace pp::bank::chain

#endif
