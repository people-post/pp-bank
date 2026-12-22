#include "bank/chain/Proven.h"

#include "ledger/chain/Types.h"

#include <algorithm>

namespace pp::bank::chain {

Roe<std::optional<ledger::ProgramAccount>> programOf(const ProvenAccount& account) {
  if (!account.wallet) {
    return std::optional<ledger::ProgramAccount>();
  }
  ledger::ProgramAccount program;
  if (!ledger::ProgramAccount::isAttachment(account.attachment) || !program.ltsFromString(account.attachment)) {
    return RoeErrorBase("not a program account");
  }
  return std::optional<ledger::ProgramAccount>(std::move(program));
}

Roe<std::pair<ProvenAccount, ledger::ProgramAccount>> programAt(ChainView& chain, uint64_t id, uint64_t program,
                                                                const std::string& what) {
  auto proven = chain.account(id);
  if (!proven) {
    return proven.error();
  }
  auto account = programOf(proven.value());
  if (!account) {
    return RoeErrorBase(what + " " + std::to_string(id) + ": " + account.error().message);
  }
  if (!account.value() || account.value()->program != program) {
    return RoeErrorBase(what + " " + std::to_string(id) + " is not there");
  }
  return std::make_pair(std::move(proven.value()), std::move(*account.value()));
}

Roe<Finality> finalityOf(const ProvenAccount& genesis) {
  if (!genesis.wallet) {
    return RoeErrorBase("no genesis account");
  }
  ledger::GenesisAccountMeta meta;
  if (!meta.ltsFromString(genesis.attachment)) {
    return RoeErrorBase("the genesis account's config does not read");
  }
  const uint64_t slot = meta.config.slotDuration;
  if (slot == 0) {
    return RoeErrorBase("the chain's config has no slot duration");
  }
  const auto slotsOf = [slot](uint64_t seconds) { return seconds / slot + (seconds % slot != 0 ? 1 : 0); };
  Finality out;
  out.slotDuration = slot;
  out.creditSlots = out.countSlots = slotsOf(meta.config.finalitySeconds);
  if (meta.hasPending) {
    if (meta.pending.config.slotDuration != slot) {
      return RoeErrorBase("a pending config changes the slot duration");
    }
    const uint64_t pending = slotsOf(meta.pending.config.finalitySeconds);
    out.creditSlots = std::max(out.creditSlots, pending);
    out.countSlots = std::min(out.countSlots, pending);
  }
  return out;
}

ledger::program::Network networkOf(const ledger::BlockChainConfig& config) {
  ledger::program::Network network;
  network.slotDuration = config.slotDuration;
  for (const auto& entry : config.programs.params) {
    network.params.emplace(entry.program, entry.bytes);
  }
  network.renewalSeconds = config.checkpoint.minAgeSeconds;
  network.finalitySeconds = config.finalitySeconds;
  network.networkId = config.networkId;
  return network;
}

ledger::program::AccountView viewOf(const ProvenAccount& proven, const ledger::ProgramAccount& program) {
  ledger::program::AccountView view;
  view.wallet = proven.wallet.value_or(ledger::Wallet{});
  view.program = std::make_shared<const ledger::ProgramAccount>(program);
  return view;
}

} // namespace pp::bank::chain
