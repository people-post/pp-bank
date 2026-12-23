#include "bank/chain/programs/Vault.h"

#include "ledger/program/Bond.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Bytes.h"
#include "ledger/program/Distribution.h"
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

std::vector<ledger::program::Node> distributionsOf(const VaultClose& close) {
  if (close.shards.empty()) {
    return {close.root};
  }
  std::vector<ledger::program::Node> out;
  for (const ledger::program::Node& node : close.shards) {
    if (node.sum != 0) {
      out.push_back(node);
    }
  }
  return out;
}

CallRecord closeCall(uint64_t vaultId, const VaultClose& close) {
  namespace distribution = ledger::program::distribution;
  ledger::program::bond::Settlement args;
  args.shards = close.shards;
  CallRecord call;
  call.kind = engine::RecordKind::Close;
  call.object = engine::objectOf(vaultId);
  call.account = vaultId;
  call.program = ledger::program::BuiltIn::VAULT;
  call.method = vault::M_CLOSE;
  call.args = args.encode();
  call.newAccountIds = close.ids;
  // Each distribution as the bond's `distribute` makes it, its pot and `held` at their largest.
  for (const ledger::program::Node& node : distributionsOf(close)) {
    const distribution::Terms terms{node.hash, node.sum, close.shards.empty() ? close.depth : close.shardDepth,
                                    ledger::program::kMaxAmount};
    ledger::ProgramAccount made;
    made.program = ledger::program::BuiltIn::DISTRIBUTION;
    made.terms = terms.encode();
    made.onEnd = ledger::AccountIds::ID_RECYCLE;
    made.capacity = terms.capacityNeeded();
    made.held = ledger::program::kMaxAmount;
    call.made.push_back(std::move(made));
  }
  // Its effects (pp-ledger WIRE_SCHEMA, the vault): its state, and for each payout it cancels the payout and, for a
  // return, its deposit; `held` and a native delta; the recycle account's delta (an empty pot, or rounding); each
  // distribution's first record, delta and `held`. No nested call: the vault makes the distributions itself.
  std::vector<WriteBound> writes{{"state", vault::State::BYTES}};
  for (uint64_t n = 0; n < close.cancels; ++n) {
    writes.push_back({"payouts", vault::Payout::BYTES});
  }
  for (uint64_t n = 0; n < close.returns; ++n) {
    writes.push_back({"deposits", vault::Deposit::BYTES});
  }
  call.effectsBytes = effectsBound({writes, {}});
  for (const ledger::ProgramAccount& made : call.made) {
    call.effectsBytes += createdBound(made);
  }
  call.frames = {{ledger::program::BuiltIn::VAULT, vault::M_CLOSE}};
  return call;
}

CallRecord refundCall(uint64_t vaultId, uint64_t number) {
  vault::RefundArgs args;
  args.deposit = number;
  CallRecord call;
  call.kind = engine::RecordKind::Refund;
  call.object = engine::objectOf(number);
  call.account = vaultId;
  call.program = ledger::program::BuiltIn::VAULT;
  call.method = vault::M_REFUND;
  call.args = args.encode();
  // Its effects (pp-ledger WIRE_SCHEMA, the vault): the deposit's record, `held` and a native delta; the sender's
  // delta; no nested call.
  call.effectsBytes = effectsBound({{{"deposits", vault::Deposit::BYTES}}, {}});
  call.frames = {{ledger::program::BuiltIn::VAULT, vault::M_REFUND}};
  return call;
}

} // namespace pp::bank::chain::programs
