#include "bank/engine/Periods.h"

#include <utility>

namespace pp::bank::engine {

std::optional<uint64_t> SlotClock::slotAt(int64_t timeMs) const {
  if (slotMs == 0 || timeMs < genesisMs) {
    return std::nullopt;
  }
  return (static_cast<uint64_t>(timeMs) - static_cast<uint64_t>(genesisMs)) / slotMs;
}

Periods::Periods(ledger::program::series::Terms terms, SlotClock clock) : terms_(std::move(terms)), clock_(clock) {}

std::optional<uint64_t> Periods::periodAt(int64_t timeMs) const {
  const auto slot = clock_.slotAt(timeMs);
  if (!slot || terms_.periodSlots == 0 || *slot < terms_.startSlot) {
    return std::nullopt;
  }
  return (*slot - terms_.startSlot) / terms_.periodSlots;
}

std::optional<uint64_t> Periods::startOf(uint64_t period) const {
  return terms_.startOf(period);
}

} // namespace pp::bank::engine
