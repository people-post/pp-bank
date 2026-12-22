#ifndef PP_BANK_CONTRACT_LEAVES_H
#define PP_BANK_CONTRACT_LEAVES_H

#include "bank/contract/Account.h"

#include <cstdint>
#include <string>
#include <string_view>

/**
 * The period's tree's leaves (pp-specs contracts/bank FORMATS § 6): an account's and a hold's are pp-ledger's owned
 * leaves, made by its code; a full-profile wallet's is the bank's own kind.
 */
namespace pp::bank::contract {

/** `0x02 ‖ H("pp-ledger/claim-leaf/v1" ‖ salt ‖ raw Account ID)`, by pp-ledger's code. `salt` is 32 bytes. */
std::string accountLeafKey(std::string_view salt, const AccountId& account);
/** `0x03 ‖ H("pp-ledger/hold-leaf/v1" ‖ salt ‖ payer ‖ payee ‖ u64 expirySlot)`, by pp-ledger's code. */
std::string holdLeafKey(std::string_view salt, const AccountId& payer, const AccountId& payee, uint64_t expirySlot);

constexpr uint8_t WALLET_LEAF_KIND = 0x80;
/** `0x80 ‖ H("pp-bank/wallet-leaf/v1" ‖ salt ‖ LenUtf8 wallet_id)`. `salt` is 32 bytes. */
std::string walletLeafKey(std::string_view salt, std::string_view walletId);
/** A wallet leaf's salt in period `p`: `H("pp-bank/salt/v1" ‖ seed ‖ u64 p)`, `seed` the bank's 32 bytes. */
std::string walletSalt(std::string_view seed, uint64_t period);

} // namespace pp::bank::contract

#endif
