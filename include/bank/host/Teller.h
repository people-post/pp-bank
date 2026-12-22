#ifndef PP_BANK_HOST_TELLER_H
#define PP_BANK_HOST_TELLER_H

#include "bank/engine/Bank.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string_view>

/**
 * Where both bindings hand in their calls (projects/host DESIGN): one at a time to the bank, the one writer, at the
 * time the host's clock gives.
 */
namespace pp::bank::host {

/** UTC Unix milliseconds. */
using NowMs = std::function<int64_t()>;

/** The system clock, in UTC Unix milliseconds. */
int64_t systemNowMs();

class Teller {
public:
  Teller(std::unique_ptr<engine::Bank> bank, NowMs now);

  /** The call named `call` with this request body (CALLS), now. Any thread. */
  engine::Answer call(std::string_view call, std::string_view body);
  /** The releases signed ahead that are due now (engine::Bank::tick). Any thread. */
  ResultOrError<size_t, RoeErrorBase> tick();
  /** The bank's audience, which a binding checks it serves under. */
  const std::string& audience() const { return audience_; }

  /** `use(bank, nowMs)` between calls: phase 3's ledger follower, and tests. */
  template <typename F>
  auto withBank(F&& use) {
    std::lock_guard lock(mutex_);
    return use(*bank_, now_());
  }

private:
  std::mutex mutex_;
  std::unique_ptr<engine::Bank> bank_;
  NowMs now_;
  std::string audience_;
};

} // namespace pp::bank::host

#endif
