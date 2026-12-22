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

} // namespace pp::bank::chain
