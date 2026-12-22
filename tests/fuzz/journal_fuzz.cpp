// A journal entry's body and a leg, as a customer reads them from a bank's receipt or statement (Entry::decode,
// Leg::decode). The first byte picks the decoder. What decodes encodes back to the same bytes.

#include "bank/contract/Journal.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  using namespace pp::bank::contract;
  if (size == 0) {
    return 0;
  }
  const std::string_view bytes(reinterpret_cast<const char*>(data) + 1, size - 1);
  if (data[0] % 2 == 0) {
    if (auto entry = Entry::decode(bytes); entry && entry->body() != bytes) {
      std::abort(); // one body per entry
    }
  } else {
    if (auto leg = Leg::decode(bytes); leg && leg->encode() != bytes) {
      std::abort(); // one encoding per leg
    }
  }
  return 0;
}
