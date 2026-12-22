#ifndef PP_BANK_CONTRACT_ACCOUNT_H
#define PP_BANK_CONTRACT_ACCOUNT_H

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

/**
 * An account at a bank (pp-specs contracts/bank FORMATS § 1): in the small profile, the Account ID of the account's
 * key for this bank, a raw ML-DSA-65 key made from the person's identity seed and the bank's series.
 */
namespace pp::bank::contract {

/**
 * A raw Account ID: the 32-byte BLAKE2b-256 of a raw ML-DSA-65 signing key (pp-specs contracts/sharing CARD). Its
 * text is `account:` and the base64url of those bytes, with no padding.
 */
class AccountId {
public:
  constexpr static size_t BYTES = 32;
  constexpr static std::string_view TEXT_PREFIX = "account:";

  /** Exactly 32 bytes, or nothing. */
  static std::optional<AccountId> fromBytes(std::string_view bytes);
  /** The Account ID of a raw ML-DSA-65 key (1,952 bytes, not the typed blob). */
  static AccountId ofKey(std::string_view publicKey);
  /** `account:` and 43 base64url characters that decode to 32 bytes, or nothing. */
  static std::optional<AccountId> parse(std::string_view text);

  const std::string& bytes() const { return bytes_; }
  std::string text() const;

  bool operator==(const AccountId& other) const = default;

private:
  explicit AccountId(std::string bytes) : bytes_(std::move(bytes)) {}
  std::string bytes_;
};

/**
 * `H("pp-bank/account-seed/v1" ‖ Bytes32 identitySeed ‖ u64 series)`: the 32-byte seed of ML-DSA-65's key generation
 * for the account's key at the bank whose series is `series`. `identitySeed` is 32 bytes.
 */
std::string accountKeySeed(std::string_view identitySeed, uint64_t series);

/**
 * `H("pp-bank/account-state/v1" ‖ Bytes32 identitySeed ‖ u64 series ‖ u64 counter)`: the chain state the account's leaf
 * starts from, `counter` 0 at `open` and one more at each `move`. Derived, as the key is, so a restored identity
 * rebuilds its leaf keys.
 */
std::string accountState(std::string_view identitySeed, uint64_t series, uint64_t counter);

/**
 * `H("pp-bank/hold-state/v1" ‖ Bytes32 identitySeed ‖ u64 series ‖ LenUtf8 key)`: the chain state of the hold the
 * payer placed with idempotency key `key`, which its entry carries, so a restored payer finds it from its statement.
 * Never the account's own state: the payee learns it.
 */
std::string holdState(std::string_view identitySeed, uint64_t series, std::string_view key);

/** A full-profile wallet's id: `wallet:` and 1 to 120 printable ASCII characters. */
bool isWalletId(std::string_view text);

} // namespace pp::bank::contract

#endif
