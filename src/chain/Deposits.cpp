#include "bank/chain/Deposits.h"

#include "ledger/program/BuiltIn.h"
#include "ledger/program/Vault.h"

namespace pp::bank::chain {

namespace vault = ledger::program::vault;

namespace {

VaultDeposit numbered(uint64_t number, const vault::Deposit& d) {
  return VaultDeposit{number, d.sender, d.left, d.returning, d.slot, d.reference};
}

} // namespace

Deposits::Deposits(ChainView& chain, uint64_t vault) : chain_(chain), vault_(vault) {}

Roe<DepositsRead> Deposits::read(const DepositsAsk& ask) {
  // Final by the chain's own rule (ChainView::status): a deposit at or below the final block's slot. Never a slot
  // distance: `finalAt` carries the largest bound in force on the way, so a distance credits early after it is lowered.
  auto status = chain_.status();
  if (!status) {
    return status.error();
  }
  if (!status.value().stop.empty()) {
    DepositsRead stopped;
    stopped.stop = status.value().stop;
    stopped.everyPiece = true;
    return stopped;
  }
  auto chainConfig = chain_.config();
  if (!chainConfig) {
    return chainConfig.error();
  }
  auto finality = finalityOf(chainConfig.value());
  if (!finality) {
    return RoeErrorBase("the chain's config: " + finality.error().message);
  }
  auto proven = chain_.account(vault_);
  if (!proven) {
    return proven.error();
  }
  const std::string what = "vault " + std::to_string(vault_);
  auto program = programOf(proven.value());
  if (!program) {
    return RoeErrorBase(what + ": " + program.error().message);
  }
  if (!program.value() || program.value()->program != ledger::program::BuiltIn::VAULT) {
    return RoeErrorBase(what + " is not a vault");
  }
  const ledger::ProgramAccount& account = *program.value();
  auto terms = vault::Terms::decode(account.terms);
  auto state = vault::State::read(account);
  if (!terms || !state) {
    return RoeErrorBase(what + ": " + (!terms ? terms.error().message : state.error().message));
  }

  DepositsRead out;
  out.block = proven.value().block;
  out.slot = proven.value().slot;
  out.finality = finality.value();
  out.finalizedSlot = status.value().finalizedSlot;
  out.recorded = state.value().deposits;

  if (ask.newest) {
    // A final deposit read back changed: a final block rewound (DESIGN § 3, case 2). One the vault no longer keeps
    // was counted and checked, so nothing is left to compare.
    const HeldDeposit& held = *ask.newest;
    if (held.number >= out.recorded) {
      out.stop = what + " has recorded " + std::to_string(out.recorded) + " deposits, fewer than deposit " +
                 std::to_string(held.number) + " the bank holds: final blocks were rewound";
      out.everyPiece = true;
      return out;
    }
    if (auto d = vault::depositAt(account, terms.value(), state.value(), held.number); d) {
      const uint64_t keeps = d.value().left - d.value().returning;
      if (d.value().sender != held.sender || d.value().slot != held.slot || d.value().reference != held.reference ||
          keeps < held.keepsAtLeast || keeps > held.keepsAtMost) {
        out.stop = "deposit " + std::to_string(held.number) +
                   " reads back other than the bank holds it: final blocks were rewound";
        out.everyPiece = true;
        return out;
      }
    }
  }

  for (uint64_t n = ask.from; n < out.recorded && out.final.size() + out.pending.size() < ask.limit; ++n) {
    auto d = vault::depositAt(account, terms.value(), state.value(), n);
    if (!d) {
      out.stop =
          "deposit " + std::to_string(n) + " is gone from " + what + " before the bank read it: " + d.error().message;
      return out;
    }
    const VaultDeposit deposit = numbered(n, d.value());
    const bool isFinal = deposit.slot <= out.finalizedSlot && deposit.slot <= out.slot;
    if (!isFinal || !out.pending.empty()) {
      out.pending.push_back(deposit);
      continue;
    }
    if (deposit.returning != 0) {
      // Only the owner returns, and the bank holds a deposit before it returns any of it.
      out.stop = "deposit " + std::to_string(n) + " has a return the bank did not make";
      out.everyPiece = true;
      return out;
    }
    out.final.push_back(deposit);
  }

  if (ask.countedFrom && ask.periodStart && out.slot >= *ask.periodStart) {
    auto due = vault::dueBefore(account, terms.value(), state.value(), *ask.countedFrom, *ask.periodStart,
                                out.finality.countSlots);
    if (!due) {
      return RoeErrorBase(what + ": " + due.error().message);
    }
    out.due = due.value();
  }
  return out;
}

} // namespace pp::bank::chain
