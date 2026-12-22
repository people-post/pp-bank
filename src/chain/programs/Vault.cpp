#include "bank/chain/programs/Vault.h"

#include "ledger/program/BuiltIn.h"
#include "ledger/program/Vault.h"

namespace pp::bank::chain::programs {

namespace vault = ledger::program::vault;

CallRecord returnCall(uint64_t vaultId, const DepositReturn& r) {
  vault::ReturnArgs args;
  args.deposit = r.deposit;
  args.keep = r.keep;
  return CallRecord{RecordKind::Return, {vaultId, r.deposit}, vaultId, ledger::program::BuiltIn::VAULT,
                    vault::M_RETURN,    args.encode()};
}

Roe<DepositReturn> returnOf(const std::string& args) {
  auto decoded = vault::ReturnArgs::decode(args);
  if (!decoded) {
    return RoeErrorBase("not a return: " + decoded.error().message);
  }
  return DepositReturn{decoded.value().deposit, decoded.value().keep};
}

} // namespace pp::bank::chain::programs
