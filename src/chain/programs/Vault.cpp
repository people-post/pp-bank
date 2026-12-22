#include "bank/chain/programs/Vault.h"

#include "ledger/program/BuiltIn.h"
#include "ledger/program/Owner.h"
#include "ledger/program/Statement.h"
#include "ledger/program/Vault.h"

namespace pp::bank::chain::programs {

namespace vault = ledger::program::vault;

CallRecord returnCall(uint64_t vaultId, const DepositReturn& r) {
  vault::ReturnArgs args;
  args.deposit = r.deposit;
  args.keep = r.keep;
  CallRecord call;
  call.kind = engine::RecordKind::Return;
  call.object = engine::objectOf(r.deposit);
  call.account = vaultId;
  call.program = ledger::program::BuiltIn::VAULT;
  call.method = vault::M_RETURN;
  call.args = args.encode();
  // Its effects (pp-ledger WIRE_SCHEMA, the vault): the deposit's record, the payout it queues and the state, with a
  // native delta and `held`; a second account's delta as a margin; no nested call.
  call.effectsBytes = effectsBound(
      {{{"deposits", vault::Deposit::BYTES}, {"payouts", vault::Payout::BYTES}, {"state", vault::State::BYTES}}, {}});
  call.frames = {{ledger::program::BuiltIn::VAULT, vault::M_RETURN}};
  return call;
}

Roe<DepositReturn> returnOf(const std::string& args) {
  auto decoded = vault::ReturnArgs::decode(args);
  if (!decoded) {
    return RoeErrorBase("not a return: " + decoded.error().message);
  }
  return DepositReturn{decoded.value().deposit, decoded.value().keep};
}

Roe<std::string> debitOf(const engine::OwedPayout& owed) {
  auto auth = ledger::program::Authorization::decode(owed.authorization);
  if (!auth) {
    return RoeErrorBase("withdrawal " + std::to_string(owed.seq) + "'s authorization: " + auth.error().message);
  }
  return vault::debitOf(auth.value().key, auth.value().prevDebited);
}

Roe<CallRecord> withdrawCall(uint64_t vaultId, const engine::OwedPayout& owed) {
  const std::string what = "withdrawal " + std::to_string(owed.seq);
  auto auth = ledger::program::Authorization::decode(owed.authorization);
  if (!auth) {
    return RoeErrorBase(what + "'s authorization: " + auth.error().message);
  }
  auto statement = ledger::program::Statement::decode(owed.statement);
  if (!statement) {
    return RoeErrorBase(what + "'s statement: " + statement.error().message);
  }
  vault::WithdrawArgs args;
  args.owner.authorization = auth.value();
  args.owner.publicKey = owed.publicKey;
  args.owner.salt = owed.salt;
  args.owner.ids = owed.ids;
  args.amount = owed.amount;
  args.destination = owed.destination;
  args.proof = vault::WithdrawArgs::Proof::Statement;
  args.leafAmount = owed.leafAmount;
  args.statement = std::move(statement.value());
  args.other = owed.entryHash;
  CallRecord call;
  call.kind = engine::RecordKind::Payout;
  call.object = vault::debitOf(auth.value().key, auth.value().prevDebited);
  call.account = vaultId;
  call.program = ledger::program::BuiltIn::VAULT;
  call.method = vault::M_WITHDRAW;
  call.args = args.encode();
  // Its effects (pp-ledger WIRE_SCHEMA, the vault): the payout it records and the state; no money moves, and a second
  // account as a margin; no nested call.
  call.effectsBytes = effectsBound({{{"payouts", vault::Payout::BYTES}, {"state", vault::State::BYTES}}, {}});
  call.frames = {{ledger::program::BuiltIn::VAULT, vault::M_WITHDRAW}};
  return call;
}

CallRecord payCall(uint64_t vaultId, uint64_t number) {
  vault::PayArgs args;
  args.payout = number;
  CallRecord call;
  call.kind = engine::RecordKind::Pay;
  call.object = engine::objectOf(number);
  call.account = vaultId;
  call.program = ledger::program::BuiltIn::VAULT;
  call.method = vault::M_PAY;
  call.args = args.encode();
  // Its effects: the payout paid, a return's deposit lowered, the vault's `held` and native balance down and the
  // destination's up; a third account as a margin; no nested call.
  call.effectsBytes = effectsBound({{{"payouts", vault::Payout::BYTES}, {"deposits", vault::Deposit::BYTES}}, {}, {}});
  call.frames = {{ledger::program::BuiltIn::VAULT, vault::M_PAY}};
  return call;
}

} // namespace pp::bank::chain::programs
