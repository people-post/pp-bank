#ifndef PP_BANK_CHAIN_PROGRAMS_SERIES_H
#define PP_BANK_CHAIN_PROGRAMS_SERIES_H

#include "bank/chain/Records.h"

#include <cstdint>
#include <string>

/** The series' adapter (projects/ledger DESIGN § 1): the bank's commitment to pp-ledger's `commit` and back. */
namespace pp::bank::chain::programs {

/** A period's commitment as the anchor makes it. */
struct Commitment {
  uint64_t period{0};
  /** 32 bytes: the period's tree. */
  std::string root;
  uint64_t total{0};
  uint8_t depth{0};
  uint64_t lastSequence{0};
  /** The series' last. */
  bool final{false};
  /** The deposits it counts as credited (PG047). */
  uint64_t deposits{0};

  bool operator==(const Commitment&) const = default;
};

/**
 * `commit` of `series` for `c.period`, refused by the chain unless it is the one due (PG049); `pay` is what it pays in
 * for a late one's fee (the rest comes back).
 */
CallRecord commitCall(uint64_t series, const Commitment& c, uint64_t pay = 0);

/** A `commit` call's arguments, read back. */
Roe<Commitment> commitmentOf(const std::string& args);
/** The commitment a packed `commit` record makes, read back. */
Roe<Commitment> commitmentIn(const std::string& record);

} // namespace pp::bank::chain::programs

#endif
