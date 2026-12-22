// A payment note, as a payee's app reads it from a payer (PaymentNote::fromJson). A note read is well formed, and
// reads back the same from its own JSON.

#include "bank/contract/PaymentNote.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  using namespace pp::bank::contract;
  auto note = PaymentNote::fromJson(std::string_view(reinterpret_cast<const char*>(data), size));
  if (!note) {
    return 0;
  }
  if (note->authId.size() != 32 || note->nonce.size() != 32) {
    std::abort();
  }
  auto again = PaymentNote::fromJson(note->toJson());
  if (!again || again->series != note->series || again->credited != note->credited || again->authId != note->authId ||
      again->nonce != note->nonce || again->payer != note->payer) {
    std::abort();
  }
  return 0;
}
