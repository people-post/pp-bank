#ifndef PP_BANK_CONTRACT_CALLS_H
#define PP_BANK_CONTRACT_CALLS_H

#include "bank/contract/Account.h"
#include "bank/contract/Refusal.h"

#include "common/CodedFailure.h"
#include "common/ExtArea.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

/**
 * The bank's signed calls (pp-specs contracts/bank CALLS § Signed calls): each call's fields, the bytes its signature
 * covers, and its request body. The bytes are
 *
 *   "pp-bank:<call>" ‖ 00 ‖ u8 1 ‖ LenUtf8 audience ‖ LenUtf8 account ‖ …the call's fields… ‖ i64 timestamp ‖ ext area
 *
 * The body carries the call's own fields in CALLS § Encoding's forms (u64 as decimal strings, bytes as base64url, a u32
 * as a JSON number) and pp's envelope in the relay's (`sign_version` and `timestamp` JSON numbers, `ext_b64` and the
 * typed `signature` standard base64). This is the codec only: whether the audience is this bank's, the time window,
 * the account and the call's own rules are the bank's to check.
 */
namespace pp::bank::contract {

/** The calls, signed or not, in CALLS' order. */
enum class CallName : uint8_t {
  Open,
  Balance,
  Statement,
  DepositRef,
  Transfer,
  Hold,
  Capture,
  Release,
  Refund,
  Withdraw,
  Move,
  Proof,
  Watch,
  Describe,
  Anchors,
};

/** `open`, `deposit_ref`, …: the name in the HTTPS path, the Amp envelope and the signed domain. */
std::string_view nameOf(CallName call);
/** The call of this name, or nothing (the bank answers `unsupported`). */
std::optional<CallName> callNamed(std::string_view name);
/** Whether the call is signed (every call but `describe` and `anchors`). */
bool isSigned(CallName call);

/** The sign version of every call's bytes (`u8 1` after the domain; `sign_version` in the body). */
inline constexpr uint8_t SIGN_VERSION = 1;
/** A typed blob's algorithm byte for ML-DSA-65, the only one a small bank takes. */
inline constexpr uint8_t TYPED_ML_DSA_65 = 1;
/** The range of an idempotency key's UTF-8 bytes (BA004). */
inline constexpr size_t MAX_CALL_KEY_BYTES = 128;
/** A hold's reference, at most. */
inline constexpr size_t MAX_HOLD_REFERENCE_BYTES = 256;
/** `statement`'s `limit`: 1 to this. */
inline constexpr uint32_t MAX_STATEMENT_LIMIT = 100;

struct OpenFields {
  /** Typed: `u8 1 ‖` the raw ML-DSA-65 key. */
  std::string publicKey;
  /** 32 bytes: the account's state with `counter` 0. */
  std::string state;
  /** Empty when the bank's provider asks for none. */
  std::string providerReceipt;
  bool operator==(const OpenFields&) const = default;
};

struct BalanceFields {
  bool operator==(const BalanceFields&) const = default;
};

struct StatementFields {
  /** A journal `seq`; 0 from the start. */
  uint64_t after{0};
  /** 1 to 100. */
  uint32_t limit{0};
  bool operator==(const StatementFields&) const = default;
};

struct DepositRefFields {
  /** 32 bytes. */
  std::string refNonce;
  bool operator==(const DepositRefFields&) const = default;
};

struct TransferFields {
  std::string key;
  AccountId payee;
  uint64_t credited{0};
  /** 32 bytes. */
  std::string nonce;
  /** pp-ledger's encoded `pp-ledger:leaf-debit` authorization. */
  std::string authorization;
  bool operator==(const TransferFields&) const = default;
};

struct HoldFields {
  std::string key;
  AccountId payee;
  uint64_t expirySlot{0};
  uint64_t credited{0};
  /** 32 bytes. */
  std::string nonce;
  /** 32 bytes: the payer's hold state for `key`. */
  std::string holdState;
  /** The payer's, at most 256 bytes. */
  std::string reference;
  std::string authorization;
  /** 32 bytes. */
  std::string releaseNonce;
  /** The release signed ahead, an encoded authorization; empty for none. */
  std::string release;
  bool operator==(const HoldFields&) const = default;
};

/** `capture` and `release`: the same fields, by the call they belong to. */
template <CallName CALL>
struct HoldSpendFields {
  std::string key;
  /** The hold's entry `seq`. */
  uint64_t hold{0};
  uint64_t credited{0};
  /** 32 bytes. */
  std::string nonce;
  std::string authorization;
  bool operator==(const HoldSpendFields&) const = default;
};
using CaptureFields = HoldSpendFields<CallName::Capture>;
using ReleaseFields = HoldSpendFields<CallName::Release>;

struct RefundFields {
  std::string key;
  /** The original movement's entry `seq`. */
  uint64_t original{0};
  uint64_t credited{0};
  /** 32 bytes. */
  std::string nonce;
  std::string authorization;
  bool operator==(const RefundFields&) const = default;
};

struct WithdrawFields {
  std::string key;
  uint64_t amount{0};
  /** A ledger account number. */
  uint64_t destination{0};
  std::string authorization;
  bool operator==(const WithdrawFields&) const = default;
};

struct MoveFields {
  std::string key;
  /** 32 bytes: the account's state with the next `counter`. */
  std::string newState;
  uint64_t credited{0};
  /** 32 bytes. */
  std::string nonce;
  std::string authorization;
  bool operator==(const MoveFields&) const = default;
};

struct ProofFields {
  uint64_t period{0};
  bool operator==(const ProofFields&) const = default;
};

struct WatchFields {
  bool operator==(const WatchFields&) const = default;
};

/** One signed call's own fields; the alternatives in `CallName`'s order, so the index is the call. */
using CallFields =
    std::variant<OpenFields, BalanceFields, StatementFields, DepositRefFields, TransferFields, HoldFields,
                 CaptureFields, ReleaseFields, RefundFields, WithdrawFields, MoveFields, ProofFields, WatchFields>;

/** A signed call as its body carries it. */
struct SignedCall {
  /** The bank's transport PeerId, as text. */
  std::string audience;
  AccountId account;
  CallFields fields;
  /** UTC Unix milliseconds. */
  int64_t timestamp{0};
  ExtArea ext;
  /** Typed: `u8 1 ‖` the ML-DSA-65 signature; empty before `sign`. */
  std::string signature;

  CallName call() const { return static_cast<CallName>(fields.index()); }
  /** The bytes the signature covers. */
  std::string signedBytes() const;
  /**
   * The call's own fields alone, as the signature covers them: what an idempotency key binds (CALLS § Calls that lower
   * a leaf), so a retry signed again with another timestamp is the same call.
   */
  std::string fieldBytes() const;
  /** Signs `signedBytes()` with the account's raw ML-DSA-65 secret key. False if the key is refused. */
  bool sign(std::string_view secretKey);
  /**
   * Whether `signature` is ML-DSA-65's over `signedBytes()` by this raw public key. A signature of another algorithm
   * doesn't verify.
   */
  bool verifies(std::string_view publicKey) const;
  /** For `open`: whether `account` is the Account ID of the key it carries (else the bank answers `bad_signature`). */
  bool accountMatchesOpenKey() const;

  /** The request body. */
  std::string toJson() const;
  /**
   * The body of a call to `call`, refused in CALLS' order up to the request's form: `sign_version` missing or below 1
   * (`client_upgrade_required`), above 1 or not a whole number (`bank_upgrade_required`); `audience` missing, empty or
   * not `audience` when one is given (`wrong_audience`: a bank gives its own, so a malformed request for another bank
   * is refused for its audience); then any field missing, of the wrong form or out of its range (`invalid_request`).
   * Fields it doesn't know are ignored. `call` must be signed.
   */
  static CodedRoe<SignedCall, Refusal> fromJson(CallName call, std::string_view json, std::string_view audience = {});

  bool operator==(const SignedCall&) const = default;
};

/** `{ "error": code }`. */
std::string refusalJson(Refusal refusal);

} // namespace pp::bank::contract

#endif
