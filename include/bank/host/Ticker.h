#ifndef PP_BANK_HOST_TICKER_H
#define PP_BANK_HOST_TICKER_H

#include "bank/host/Teller.h"

#include "common/ThreadExecutor.h"

#include <chrono>

namespace pp::bank::host {

/**
 * Ticks a teller every `every` on a thread of its own, so the releases signed ahead are applied soon after their
 * period starts even when no call comes (the engine applies them before any other entry too). A failed tick is logged
 * and tried again at the next.
 */
class Ticker {
public:
  Ticker(Teller& teller, std::chrono::milliseconds every);
  /** Stops: no tick after it returns. */
  ~Ticker();
  Ticker(const Ticker&) = delete;
  Ticker& operator=(const Ticker&) = delete;

private:
  void next();

  Teller& teller_;
  std::chrono::milliseconds every_;
  ThreadExecutor executor_;
};

} // namespace pp::bank::host

#endif
