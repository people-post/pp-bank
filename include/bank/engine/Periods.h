#ifndef PP_BANK_ENGINE_PERIODS_H
#define PP_BANK_ENGINE_PERIODS_H

#include "ledger/program/Series.h"

#include <cstdint>
#include <optional>

/**
 * A bank's periods are its series' (pp-specs contracts/bank FORMATS § 3): the series' terms place period `n` in slots,
 * and the network's slot clock places slots in time.
 */
namespace pp::bank::engine {

/** The network's slots in time: slot 0 starts at `genesisMs`, each `slotMs` long. */
struct SlotClock {
  int64_t genesisMs{0};
  uint64_t slotMs{0};

  /** The slot `timeMs` falls in, or nothing before genesis (or with no slot length). */
  std::optional<uint64_t> slotAt(int64_t timeMs) const;
};

class Periods {
public:
  /** `terms.periodSlots` and `clock.slotMs` above 0. */
  Periods(ledger::program::series::Terms terms, SlotClock clock);

  /** The period `timeMs` falls in, or nothing before the series' first. */
  std::optional<uint64_t> periodAt(int64_t timeMs) const;
  /** The slot period `period` starts at, or nothing past range. */
  std::optional<uint64_t> startOf(uint64_t period) const;

  const ledger::program::series::Terms& terms() const { return terms_; }
  const SlotClock& clock() const { return clock_; }

private:
  ledger::program::series::Terms terms_;
  SlotClock clock_;
};

} // namespace pp::bank::engine

#endif
