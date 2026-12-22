#include "bank/contract/Refusal.h"

#include <array>

namespace pp::bank::contract {

namespace {

struct Row {
  Refusal refusal;
  std::string_view code;
  int status;
};

constexpr std::array<Row, 19> TABLE = {{
    {Refusal::WrongAudience, "wrong_audience", 401},
    {Refusal::StaleTimestamp, "stale_timestamp", 401},
    {Refusal::BadSignature, "bad_signature", 401},
    {Refusal::ClientUpgradeRequired, "client_upgrade_required", 426},
    {Refusal::BankUpgradeRequired, "bank_upgrade_required", 400},
    {Refusal::InvalidRequest, "invalid_request", 400},
    {Refusal::NotRegistered, "not_registered", 403},
    {Refusal::UnknownAccount, "unknown_account", 404},
    {Refusal::UnknownPayee, "unknown_payee", 404},
    {Refusal::Insufficient, "insufficient", 409},
    {Refusal::OverCap, "over_cap", 409},
    {Refusal::StaleDebit, "stale_debit", 409},
    {Refusal::BadAuthorization, "bad_authorization", 400},
    {Refusal::StateReused, "state_reused", 409},
    {Refusal::HoldGone, "hold_gone", 410},
    {Refusal::KeyReused, "key_reused", 409},
    {Refusal::Frozen, "frozen", 403},
    {Refusal::Unsupported, "unsupported", 400},
    {Refusal::Busy, "busy", 503},
}};

const Row& rowOf(Refusal refusal) {
  for (const auto& row : TABLE) {
    if (row.refusal == refusal) {
      return row;
    }
  }
  return TABLE[0];
}

} // namespace

std::string_view codeOf(Refusal refusal) {
  return rowOf(refusal).code;
}

int statusOf(Refusal refusal) {
  return rowOf(refusal).status;
}

std::optional<Refusal> refusalOf(std::string_view code) {
  for (const auto& row : TABLE) {
    if (row.code == code) {
      return row.refusal;
    }
  }
  return std::nullopt;
}

} // namespace pp::bank::contract
