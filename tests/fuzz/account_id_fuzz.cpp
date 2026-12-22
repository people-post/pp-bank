// An account's id as text, as a bank reads it in a call and a customer in a payment or a card (AccountId::parse,
// fromBase64Url, fromDecimal). What parses prints back as the same text.

#include "bank/contract/Account.h"
#include "bank/contract/Encoding.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  using namespace pp::bank::contract;
  const std::string_view text(reinterpret_cast<const char*>(data), size);
  if (auto id = AccountId::parse(text); id && id->text() != text) {
    std::abort();
  }
  if (auto bytes = fromBase64Url(text); bytes && base64Url(*bytes) != text) {
    std::abort();
  }
  if (auto value = fromDecimal(text); value && decimal(*value) != text) {
    std::abort();
  }
  return 0;
}
