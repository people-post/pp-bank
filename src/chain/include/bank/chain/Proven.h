#ifndef PP_BANK_CHAIN_PROVEN_H
#define PP_BANK_CHAIN_PROVEN_H

#include "bank/chain/ChainView.h"

#include "ledger/chain/Types.h"
#include "ledger/ledger/ProgramAccount.h"
#include "ledger/program/Program.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

/** What the bank reads from a proven account's attachment (projects/ledger DESIGN § 2). */
namespace pp::bank::chain {

/** The program account a proven account is: none when it isn't there; an error when it is another kind of account. */
Roe<std::optional<ledger::ProgramAccount>> programOf(const ProvenAccount& account);

/** Account `id` proven and the program account it is, of `program`: an error when it is not there or another. */
Roe<std::pair<ProvenAccount, ledger::ProgramAccount>> programAt(ChainView& chain, uint64_t id, uint64_t program,
                                                                const std::string& what);

/**
 * The finality distance in slots, `ceil(finalitySeconds / slotDuration)` as pp-ledger's series counts it, from the
 * chain's config as the genesis account proves it (never the status's word). With a change pending the two differ:
 * a deposit is credited only past the larger, and a period's due count is taken with the smaller, which the chain may
 * count by when the commitment is included (DESIGN § 2).
 */
struct Finality {
  uint64_t slotDuration{0};
  uint64_t creditSlots{0};
  uint64_t countSlots{0};

  bool operator==(const Finality&) const = default;
};

/** From the genesis account (ledger::AccountIds::ID_GENESIS), proven. */
Roe<Finality> finalityOf(const ProvenAccount& genesis);

/** The network's parameters as a program reads them under `config` (pp-ledger's program engine reads the same). */
ledger::program::Network networkOf(const ledger::BlockChainConfig& config);

/** An account as a program reads it, from its proof and the program account it is. */
ledger::program::AccountView viewOf(const ProvenAccount& proven, const ledger::ProgramAccount& program);

} // namespace pp::bank::chain

#endif
