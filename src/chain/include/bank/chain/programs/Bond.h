#ifndef PP_BANK_CHAIN_PROGRAMS_BOND_H
#define PP_BANK_CHAIN_PROGRAMS_BOND_H

#include "bank/chain/Records.h"

#include "ledger/program/Series.h"

#include <cstddef>
#include <cstdint>

/** The bond's adapter (projects/ledger DESIGN § 1): the bank's release of its bond to pp-ledger's `release`. */
namespace pp::bank::chain::programs {

/** A bond's state, as it stores it: status, open counts, the bad period, and two kept commitments (Bond.cpp). */
constexpr size_t BOND_STATE_BYTES =
    1 + 4 + 4 + (1 + 8) + (1 + ledger::program::series::Kept::BYTES) + (1 + ledger::program::series::Kept::BYTES);

/** `release` of `bond` by its owner: its stake back to the owner; refused once released. */
CallRecord releaseCall(uint64_t bond);

} // namespace pp::bank::chain::programs

#endif
