#include "bank/host/Teller.h"

#include <chrono>

namespace pp::bank::host {

int64_t systemNowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}

Teller::Teller(std::unique_ptr<engine::Bank> bank, NowMs now)
    : bank_(std::move(bank)), now_(std::move(now)), audience_(bank_->audience()) {}

engine::Answer Teller::call(std::string_view call, std::string_view body) {
  std::lock_guard lock(mutex_);
  return bank_->handle(call, body, now_());
}

ResultOrError<size_t, RoeErrorBase> Teller::tick() {
  std::lock_guard lock(mutex_);
  return bank_->tick(now_());
}

} // namespace pp::bank::host
