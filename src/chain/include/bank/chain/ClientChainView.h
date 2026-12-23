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
  /**
   * The held certificate and its generation's tip handed to the trail just built (projects/ledger DESIGN § 2, "A rotation
   * the bank has seen bounds the old generation"); dropped once the held certificate no longer checks under it (an admin
   * set that no longer signs it, a recovery pending: as on a node). Not handed to a trail that has its generation in
   * force; kept until a tip of it checks.
   */
  void holdInto(ledger::AuthorityTrail& trail);
  /** `out`, its stop set, with the last checked tip and final block: nothing moves across a stop. */
  ChainStatus stopped(ChainStatus out) const;
  /** `STATUS`' certificate, if above the generation in force: checked, and held if the trail keeps it. Why it stops. */
  std::string weighCertificate(const ledger::Client::BeaconState& s, uint64_t tipGeneration);
  /** A tip read of the held generation, to the trail: kept if lower. An error: one of it that does not check. */
  Roe<void> offerGenerationTip(const ledger::Client::SignedTip& tip);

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
  /**
   * A certificate shown out of band that the trail keeps (its record, to hand to every new trail, and what it says), and
   * the lowest tip of its generation read: memory only, whatever a later `STATUS` shows. Dropped once a tip of that
   * generation checks (a block commits it), or a later certificate replaces it; from then on the generation of the
   * checked tip (`tip_`) never falls.
   */
  std::optional<ledger::Ledger::Record> heldRecord_;
  std::optional<ledger::BeaconCertificate> held_;
  std::optional<ledger::Client::SignedTip> heldTip_;
};

} // namespace pp::bank::chain

#endif
