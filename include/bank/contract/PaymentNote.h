#ifndef PP_BANK_CONTRACT_PAYMENT_NOTE_H
#define PP_BANK_CONTRACT_PAYMENT_NOTE_H

#include "common/ResultOrError.hpp"

#include <cstdint>
#include <string>
#include <string_view>

/**
 * A payment note (pp-specs contracts/bank FORMATS § 2, BA017): what the payer's app sends the payee so it can find the
 * payment in its leaf's credit list. Not signed: the credit list is the evidence.
 */
namespace pp::bank::contract {

struct PaymentNote {
  /** The bank's series, a ledger account number. */
  uint64_t series{0};
  /** 32 bytes: the payer's authorization's id; the credit's id is `0x01 ‖ authId`. */
  std::string authId;
  /** What the payee gains. */
  uint64_t credited{0};
  /** The credit purpose's nonce, 32 bytes. */
  std::string nonce;

  /** `{"series","auth_id","credited","nonce"}`: the numbers as decimal strings, the bytes as base64url. */
  std::string toJson() const;
  /** That object, every field present and well formed; other fields are ignored. */
  static ResultOrError<PaymentNote, RoeErrorBase> fromJson(std::string_view json);
  /** `0x01 ‖ authId`. */
  std::string creditId() const;
};

} // namespace pp::bank::contract

#endif
