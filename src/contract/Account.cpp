#include "bank/contract/Account.h"

#include "bank/contract/Encoding.h"

#include "ledger/program/Bytes.h"

#include <sodium.h>

namespace pp::bank::contract {

namespace program = ledger::program;

std::optional<AccountId> AccountId::fromBytes(std::string_view bytes) {
  if (bytes.size() != BYTES) {
    return std::nullopt;
  }
  return AccountId(std::string(bytes));
}

AccountId AccountId::ofKey(std::string_view publicKey) {
  std::string hash(BYTES, '\0');
  crypto_generichash(reinterpret_cast<unsigned char*>(hash.data()), hash.size(),
                     reinterpret_cast<const unsigned char*>(publicKey.data()), publicKey.size(), nullptr, 0);
  return AccountId(std::move(hash));
}

std::optional<AccountId> AccountId::parse(std::string_view text) {
  if (!text.starts_with(TEXT_PREFIX)) {
    return std::nullopt;
  }
  auto bytes = fromBase64Url(text.substr(TEXT_PREFIX.size()));
  if (!bytes) {
    return std::nullopt;
  }
  return fromBytes(*bytes);
}

std::string AccountId::text() const {
  return std::string(TEXT_PREFIX) + base64Url(bytes_);
}

std::string accountKeySeed(std::string_view identitySeed, uint64_t series) {
  program::Writer w;
  w.raw(identitySeed).u64(series);
  return program::taggedHash("pp-bank/account-seed/v1", w.bytes());
}

std::string accountState(std::string_view identitySeed, uint64_t series, uint64_t counter) {
  program::Writer w;
  w.raw(identitySeed).u64(series).u64(counter);
  return program::taggedHash("pp-bank/account-state/v1", w.bytes());
}

std::string holdState(std::string_view identitySeed, uint64_t series, std::string_view key) {
  program::Writer w;
  w.raw(identitySeed).u64(series).lenUtf8(key);
  return program::taggedHash("pp-bank/hold-state/v1", w.bytes());
}

bool isWalletId(std::string_view text) {
  constexpr std::string_view prefix = "wallet:";
  if (!text.starts_with(prefix)) {
    return false;
  }
  const auto name = text.substr(prefix.size());
  if (name.empty() || name.size() > 120) {
    return false;
  }
  for (char c : name) {
    if (c < 0x21 || c > 0x7E) {
      return false;
    }
  }
  return true;
}

} // namespace pp::bank::contract
