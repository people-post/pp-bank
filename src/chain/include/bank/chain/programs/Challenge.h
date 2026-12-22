#ifndef PP_BANK_CHAIN_PROGRAMS_CHALLENGE_H
#define PP_BANK_CHAIN_PROGRAMS_CHALLENGE_H

#include "bank/chain/Records.h"

#include "ledger/program/Challenge.h"

#include <cstdint>

/** The challenge's adapter (projects/ledger DESIGN § 1): the bank's answer to pp-ledger's `answer`, and back. */
namespace pp::bank::chain::programs {

/**
 * `answer` of challenge `challenge`, a challenge of `bond`: sent again once answered, it is refused. `timelyPeriods`
 * is the bond's ring (its terms'), which an answer of a timely challenge writes.
 */
CallRecord answerCall(uint64_t challenge, uint32_t timelyPeriods, const ledger::program::challenge::Answer& answer);

/** An `answer` call's answer, read back from its packed record. */
Roe<ledger::program::challenge::Answer> answerIn(const std::string& record);

} // namespace pp::bank::chain::programs

#endif
