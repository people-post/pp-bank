#include "bank/host/Ticker.h"

#include "common/Logger.h"

namespace pp::bank::host {

Ticker::Ticker(Teller& teller, std::chrono::milliseconds every) : teller_(teller), every_(every) {
  next();
}

Ticker::~Ticker() {
  executor_.Stop();
}

void Ticker::next() {
  executor_.PostAfter(every_, [this] {
    if (auto ticked = teller_.tick(); !ticked) {
      logging::getLogger("bank.host").warning << "tick failed: " << ticked.error().message;
    }
    next();
  });
}

} // namespace pp::bank::host
