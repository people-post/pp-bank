#include "bank/chain/programs/Bond.h"

#include "ledger/program/Bond.h"
#include "ledger/program/BuiltIn.h"

namespace pp::bank::chain::programs {

namespace bond = ledger::program::bond;
using ledger::program::BuiltIn;

CallRecord releaseCall(uint64_t bondId) {
  CallRecord call;
  call.kind = engine::RecordKind::Release;
  call.object = engine::objectOf(bondId);
  call.account = bondId;
  call.program = BuiltIn::BOND;
  call.method = bond::M_RELEASE;
  // Its effects (pp-ledger WIRE_SCHEMA, the bond): its state, `held` to 0 and its balance out to the owner; two
  // accounts; no nested call.
  call.effectsBytes = effectsBound({{{"state", BOND_STATE_BYTES}}, {}});
  call.frames = {{BuiltIn::BOND, bond::M_RELEASE}};
  return call;
}

} // namespace pp::bank::chain::programs
