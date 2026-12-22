#ifndef PP_BANK_CONTRACT_ENCODING_H
#define PP_BANK_CONTRACT_ENCODING_H

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

/**
 * What the bank's formats add to pp-ledger's encodings (ledger/program/Bytes.h): `i64` (two's complement, big-endian),
 * base64url with no padding, and the decimal strings JSON carries a `u64` as (pp-specs contracts/bank FORMATS § 1); and
 * the standard base64 of the signed-request envelope (CALLS § Encoding).
 */
namespace pp::bank::contract {

/** The 8 big-endian bytes of `value`'s two's complement. */
std::string i64Bytes(int64_t value);
/** The `i64` in 8 big-endian bytes. */
int64_t i64Of(uint64_t bits);

/** RFC 4648 § 5, no padding. */
std::string base64Url(std::string_view bytes);
/** RFC 4648 § 5 with no padding and no other characters, or nothing. */
std::optional<std::string> fromBase64Url(std::string_view text);

/** RFC 4648 § 4, padded: the form of pp's signed-request envelope (`ext_b64`, `signature`), as the relay's. */
std::string base64(std::string_view bytes);
/** RFC 4648 § 4, padded, nothing else; or nothing. */
std::optional<std::string> fromBase64(std::string_view text);

/** Digits only, no leading zero but `0` itself. */
std::string decimal(uint64_t value);
/** Digits only, no leading zero but `0` itself, at most 2^64 - 1; or nothing. */
std::optional<uint64_t> fromDecimal(std::string_view text);

} // namespace pp::bank::contract

#endif
