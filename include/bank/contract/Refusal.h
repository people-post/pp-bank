#ifndef PP_BANK_CONTRACT_REFUSAL_H
#define PP_BANK_CONTRACT_REFUSAL_H

#include <cstdint>
#include <optional>
#include <string_view>

/**
 * A bank's refusals (pp-specs contracts/bank CALLS § Refusals): each a code and the HTTP status it goes with, the same
 * over both bindings, answered as `{ "error": code }`. A client acts on a code only under its status.
 */
namespace pp::bank::contract {

enum class Refusal : uint8_t {
  WrongAudience = 1,
  StaleTimestamp,
  BadSignature,
  ClientUpgradeRequired,
  BankUpgradeRequired,
  InvalidRequest,
  NotRegistered,
  UnknownAccount,
  UnknownPayee,
  Insufficient,
  OverCap,
  StaleDebit,
  BadAuthorization,
  StateReused,
  HoldGone,
  KeyReused,
  Frozen,
  Unsupported,
  Busy,
};

/** `wrong_audience`, `stale_timestamp`, …: the code in `{ "error": code }`. */
std::string_view codeOf(Refusal refusal);
/** The HTTP status the code goes with. */
int statusOf(Refusal refusal);
/** The refusal of this code, or nothing for a code the table doesn't have. */
std::optional<Refusal> refusalOf(std::string_view code);

} // namespace pp::bank::contract

#endif
