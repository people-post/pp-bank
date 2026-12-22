// A signed call's body, as a bank reads it from a caller (SignedCall::fromJson). The first byte picks the call; the rest
// is the body. A call read reads back the same from its own body, with the same signed bytes.

#include "bank/contract/Calls.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  using namespace pp::bank::contract;
  if (size == 0) {
    return 0;
  }
  const auto call = static_cast<CallName>(data[0] % (static_cast<uint8_t>(CallName::Watch) + 1));
  auto read = SignedCall::fromJson(call, std::string_view(reinterpret_cast<const char*>(data + 1), size - 1));
  if (!read) {
    return 0;
  }
  if (read->call() != call) {
    std::abort();
  }
  auto again = SignedCall::fromJson(call, read->toJson());
  if (!again || !(*again == *read) || again->signedBytes() != read->signedBytes()) {
    std::abort();
  }
  return 0;
}
