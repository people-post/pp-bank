#include "bank/contract/Leaves.h"

#include "ledger/program/Bytes.h"
#include "ledger/program/Tree.h"

namespace pp::bank::contract {

namespace program = ledger::program;

std::string accountLeafKey(std::string_view salt, const AccountId& account) {
  return program::Leaf::claimKey(salt, account.bytes());
}

std::string holdLeafKey(std::string_view salt, const AccountId& payer, const AccountId& payee, uint64_t expirySlot) {
  return program::Leaf::holdKey(salt, payer.bytes(), payee.bytes(), expirySlot);
}

std::string walletLeafKey(std::string_view salt, std::string_view walletId) {
  program::Writer w;
  w.raw(salt).lenUtf8(walletId);
  return std::string(1, static_cast<char>(WALLET_LEAF_KIND)) + program::taggedHash("pp-bank/wallet-leaf/v1", w.bytes());
}

std::string walletSalt(std::string_view seed, uint64_t period) {
  program::Writer w;
  w.raw(seed).u64(period);
  return program::taggedHash("pp-bank/salt/v1", w.bytes());
}

} // namespace pp::bank::contract
