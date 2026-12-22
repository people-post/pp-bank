#include "bank/chain/programs/Vault.h"

#include "ledger/program/BuiltIn.h"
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

} // namespace pp::bank::chain::programs
