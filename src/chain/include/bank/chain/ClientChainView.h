#ifndef PP_BANK_CHAIN_CLIENTCHAINVIEW_H
#define PP_BANK_CHAIN_CLIENTCHAINVIEW_H

#include "bank/chain/ChainView.h"
#include "bank/chain/LinkedRun.h"

#include "ledger/chain/AuthorityTrail.h"
#include "ledger/client/Client.h"

#include <cstdint>
#include <optional>
#include <utility>
#include <string>

namespace pp::bank::chain {

/**
 * The chain through pp-ledger's client, over the transport the host attached to it (Amp to the operator's own relay),
 * with the checks `pp-client` makes (projects/ledger DESIGN § 2): block 0 against the pinned genesis hash, the signed
 * tip by the authority trail from block 0, the config by the same proof, the blocks under it by their hashes, a
 * program account by its proof and its attachment's hash. A relay that is wrong can stop the bank, not move its money. One thread.
 */
class ClientChainView final : public ChainView {
public:
  /** `genesisHash` is the network's, raw (32 bytes), as the operator pinned it. */
  ClientChainView(ledger::Client& client, std::string genesisHash);

  /** How far below the checked tip an account proof may be: none (DESIGN § 2, "Proven reads for money"). */
  static constexpr uint64_t PROOF_LAG_BLOCKS = 0;

  Roe<ChainStatus> status() override;
  Roe<std::vector<ledger::Ledger::ChainNode>> blocks(uint64_t from, size_t limit) override;
  Roe<ChainConfig> config() override;
  Roe<ProvenAccount> account(uint64_t id) override;
  SendResult send(const std::string& record) override;

private:
  Roe<void> checkGenesis();
  /**
   * The highest final block under the checked tip, and its slot: its `finalAt` at or before the tip's slot start, never
   * below the last one found. The search starts from `hint` (the relay's height), which moves it neither way.
   */
  Roe<std::pair<uint64_t, uint64_t>> finalBy(uint64_t hint);
  /** Block `height` (at most the checked tip), its hash the run's. */
  Roe<ledger::Ledger::Block> checkedBlock(uint64_t height);

  ledger::Client& client_;
  std::string genesisHash_;
  std::optional<ledger::Ledger::ChainNode> genesis_;
  /** The last tip checked, the trail that checked it, and the config at its epoch. */
  std::optional<ledger::Client::SignedTip> tip_;
  std::optional<ledger::AuthorityTrail> trail_;
  std::optional<ChainConfig> config_;
  /** When the checked tip's slot starts (Unix seconds, by the config at its epoch): what `finalAt` is measured by. */
  int64_t tipStartS_{0};
  /** The highest block found final, its slot and hash, and the tip it was found under: it never falls. */
  uint64_t finalized_{0};
  uint64_t finalizedSlot_{0};
  std::string finalizedHash_;
  std::optional<ledger::Client::SignedTip> finalFor_;
  LinkedRun run_;
};

} // namespace pp::bank::chain

#endif
