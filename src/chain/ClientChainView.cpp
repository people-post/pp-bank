#include "bank/chain/ClientChainView.h"

#include "ledger/chain/AccountBuffer.h"
#include "ledger/chain/ClientVerify.h"
#include "ledger/chain/Types.h"
#include "ledger/common/BinaryPack.hpp"

#include <algorithm>
#include <map>
#include <utility>

namespace pp::bank::chain {

namespace {

using ledger::Client;
using Node = ledger::Ledger::ChainNode;

RoeErrorBase failed(const std::string& what, const std::string& why) {
  return RoeErrorBase(what + ": " + why);
}

/**
 * Whether the certificate `STATUS` shows is one the trail already follows: of the generation in force or below, so on
 * chain (pp-ledger's `BeaconState::certificate`: the highest seen out of band, else the latest on chain). Nothing to
 * hold out of band and no takeover. One that does not read is not: the trail names why it does not check.
 */
bool onChainAlready(const ledger::Ledger::Record& record, uint64_t inForce) {
  auto tx = ledger::utl::binaryUnpack<ledger::Ledger::TxBeaconCert>(record.data);
  ledger::BeaconCertificate cert;
  return tx && cert.ltsFromString(tx.value().meta) && cert.generation <= inForce;
}

} // namespace

ClientChainView::ClientChainView(ledger::Client& client, std::string genesisHash)
    : client_(client), genesisHash_(std::move(genesisHash)), run_([this](uint64_t height) -> Roe<Node> {
        auto node = client_.fetchBlock(height);
        if (!node) {
          return RoeErrorBase(node.error().message);
        }
        return std::move(node.value());
      }) {}

Roe<void> ClientChainView::checkGenesis() {
  if (genesis_) {
    return {};
  }
  auto genesis = client_.fetchBlock(0);
  if (!genesis) {
    return failed("block 0", genesis.error().message);
  }
  // A relay on another network, or not started with the pinned hash, stops the bank before anything else.
  if (auto ok = ledger::verify::checkGenesis(genesis.value(), genesisHash_); !ok) {
    return failed("block 0 is not the pinned genesis", ok.error().message);
  }
  genesis_ = std::move(genesis.value());
  return {};
}

Roe<ChainStatus> ClientChainView::status() {
  if (auto ok = checkGenesis(); !ok) {
    return ok.error();
  }
  auto state = client_.fetchBeaconState();
  if (!state) {
    return failed("status", state.error().message);
  }
  const auto& s = state.value();
  if (!s.signedTip) {
    return RoeErrorBase("status: the relay shows no signed tip yet");
  }
  const auto& tip = *s.signedTip;
  if (tip_ && tip.generation < tip_->generation) {
    // The generation of a checked tip never falls: once a block commits one, a relay that leaves that block out (still
    // syncing, or wrong) shows the older generation going on, perhaps beside a certificate that block committed. Judged
    // before anything is read under the tip, so nothing it shows is weighed (an equivocation included): a wait, never a
    // stop. Unverified, the tip's generation only refuses here; it takes nothing.
    return RoeErrorBase("waiting: beacon generation " + std::to_string(tip_->generation) +
                        " signed the tip checked last, at block " + std::to_string(tip_->height) + ", and generation " +
                        std::to_string(tip.generation) + "'s tip is at block " + std::to_string(tip.height) +
                        ": until the relay shows generation " + std::to_string(tip_->generation) + "'s chain");
  }
  ChainStatus out;
  // Stop, don't guess (pp-ledger SERVICE_API § Following): an equivocation against the generation of the tip checked
  // last or a later one; with none checked yet (a start), any. One against an older generation is ignored, as a node
  // ignores evidence against a superseded generation: the checked floor judges it, never the generation of the tip
  // `STATUS` shows, which a relay could raise to hide evidence.
  if (s.equivocation && (!tip_ || s.equivocation->generation() >= tip_->generation)) {
    out.stop = "the relay holds an equivocation: beacon generation " + std::to_string(s.equivocation->generation()) +
               " signed two blocks at height " + std::to_string(s.equivocation->height());
    return stopped(out);
  }
  // The config the proof shows at the tip's epoch, kept only once the tip checks under it.
  std::optional<ChainConfig> config;
  std::optional<int64_t> tipStartS;
  if (!tip_ || !(*tip_ == tip) || !trail_) {
    auto tipBlock = client_.fetchBlock(tip.height);
    if (!tipBlock) {
      return failed("block " + std::to_string(tip.height), tipBlock.error().message);
    }
    if (auto ok = ledger::verify::checkBlocksUnderTip(tip, {tipBlock.value()}); !ok) {
      return failed("signed tip", ok.error().message);
    }
    auto proof = client_.fetchAuthorityProof(tip.height);
    if (!proof) {
      return failed("authority proof", proof.error().message);
    }
    auto trail =
        ledger::verify::authorityAt(*genesis_, genesisHash_, proof.value(), tip.height, tipBlock.value().block.epoch);
    if (!trail) {
      return failed("authority", trail.error().message);
    }
    // The config as the same proof left it at the tip's epoch: in force, and an update not yet (pp-ledger's trail).
    config = ChainConfig{trail.value().config(), trail.value().pending()};
    const auto& inForce = trail.value().config();
    tipStartS = inForce.genesisTime + static_cast<int64_t>(tipBlock.value().block.slot * inForce.slotDuration);
    trail_.reset();
    trail_.emplace(std::move(trail.value()));
    holdInto(*trail_);
  }

  // Stop, don't guess: a takeover under way.
  out.stop = weighCertificate(s, tip.generation);
  if (!out.stop.empty()) {
    return stopped(out);
  }
  // Every tip read of the held generation bounds the older ones (B038): the relay's lowest, then its newest.
  for (const auto* read : {&s.generationTip, &s.signedTip}) {
    if (*read) {
      if (auto ok = offerGenerationTip(**read); !ok) {
        return failed("generation tip", ok.error().message);
      }
    }
  }
  if (auto ok = trail_->verifyTip(tip); !ok) {
    trail_.reset();
    if (held_ && heldTip_ && tip.generation < held_->generation && tip.height >= heldTip_->height) {
      // A wait, never a stop: it heals once a block commits the held generation (DESIGN § 2).
      // "waiting:" first, so an operator or a monitor tells it from a transport failure.
      return RoeErrorBase("waiting: beacon generation " + std::to_string(held_->generation) +
                          " (its certificate held, not on chain yet) signed block " + std::to_string(heldTip_->height) +
                          ", and generation " + std::to_string(tip.generation) + "'s tip is at block " +
                          std::to_string(tip.height) + ": until a block commits generation " +
                          std::to_string(held_->generation));
    }
    return failed("signed tip", ok.error().message);
  }
  const bool newTip = !finalFor_ || !(*finalFor_ == tip);
  if (newTip && !finalizedHash_.empty()) {
    // The block found final never falls: a tip below it is stale (ask again), and one it is not under rewound a final
    // block (Stop, don't guess). Either way the last checked tip stays; `trail_` already holds the new tip's trail,
    // which the next tip checks against as well (it only grows), and nothing reads it for the old tip.
    if (tip.height < finalized_) {
      return failed("signed tip", "at " + std::to_string(tip.height) + ", below block " + std::to_string(finalized_) +
                                      " found final: a stale tip, ask again");
    }
    if (auto ok = run_.cover(finalized_, tip.height, tip.blockHash); !ok) {
      return failed("block " + std::to_string(finalized_), ok.error().message);
    }
    if (run_.hashAt(finalized_) != finalizedHash_) {
      out.stop = "block " + std::to_string(finalized_) +
                 ", final under an earlier tip, is not under the signed tip at " + std::to_string(tip.height) +
                 ": a final block rewound";
      return stopped(out);
    }
  }
  tip_ = tip;
  if (held_ && tip.generation >= held_->generation) {
    // A block commits the held generation (the trail has it in force): from here the checked tip's generation bounds.
    heldRecord_.reset();
    held_.reset();
    heldTip_.reset();
  }
  if (config) {
    config_ = std::move(config);
    tipStartS_ = *tipStartS;
  }
  out.tip = tip.height;
  out.relayFinalized = s.finalizedHeight.value_or(0);
  // Once per checked tip: the steps ask for the status several times between tips.
  if (newTip) {
    auto final = finalBy(out.relayFinalized);
    if (!final) {
      return final.error();
    }
    finalized_ = final.value().first;
    finalizedSlot_ = final.value().second;
    if (finalized_ > 0) { // block 0 is the pinned genesis: nothing to keep
      finalizedHash_ = run_.hashAt(finalized_).value_or(std::string());
    }
    finalFor_ = tip;
  }
  out.finalized = finalized_;
  out.finalizedSlot = finalizedSlot_;
  return out;
}

ChainStatus ClientChainView::stopped(ChainStatus out) const {
  // Nothing moves across a stop: the tip stays the last one checked.
  out.tip = tip_ ? tip_->height : 0;
  out.finalized = finalized_;
  out.finalizedSlot = finalizedSlot_;
  return out;
}

void ClientChainView::holdInto(ledger::AuthorityTrail& trail) {
  // Under a proof that commits the held generation, a tip must be of it or later (verifyTip): nothing to bound. The pair
  // is kept until such a tip checks.
  if (!held_ || held_->generation <= trail.beacon().generation) {
    return;
  }
  // Checked again under each trail, as a node re-checks what it holds: an admin set that no longer signs it, or a
  // recovery pending (the admin set frozen), drops it.
  if (!trail.acceptOutOfBand(*heldRecord_)) {
    heldRecord_.reset();
    held_.reset();
    heldTip_.reset();
    return;
  }
  if (heldTip_ && !trail.acceptGenerationTip(*heldTip_)) {
    heldTip_.reset();
  }
}

std::string ClientChainView::weighCertificate(const ledger::Client::BeaconState& s, uint64_t tipGeneration) {
  if (s.certificate && !onChainAlready(*s.certificate, trail_->authority().beacon.generation)) {
    auto cert = trail_->acceptOutOfBand(*s.certificate);
    if (!cert) {
      return "the relay shows a certificate that does not check: " + cert.error().message;
    }
    // Kept by the trail when higher than the one held, or a cutover over none at its generation (B039): held from now
    // on, and the tip of the one it replaces goes with it.
    const auto& seen = trail_->seenCertificate();
    if (seen && (!held_ || seen->ltsToString() != held_->ltsToString())) {
      heldRecord_ = *s.certificate;
      held_ = *seen;
      heldTip_.reset();
    }
  }
  if (held_ && held_->generation > tipGeneration && held_->hasCutover()) {
    return "a takeover under way: beacon generation " + std::to_string(held_->generation) +
           " is certified, cutover at block " + std::to_string(held_->cutoverHeight);
  }
  return {};
}

Roe<void> ClientChainView::offerGenerationTip(const ledger::Client::SignedTip& tip) {
  if (!held_ || tip.generation != held_->generation || held_->generation <= trail_->beacon().generation) {
    return {}; // none held, another generation's (a relay that knows more), or the held one committed: skipped
  }
  auto taken = trail_->acceptGenerationTip(tip);
  if (!taken) {
    return RoeErrorBase(taken.error().message);
  }
  if (taken.value()) {
    heldTip_ = trail_->generationTip();
  }
  return {};
}

Roe<std::vector<Node>> ClientChainView::blocks(uint64_t from, size_t limit) {
  if (!tip_) {
    return RoeErrorBase("blocks: no tip checked yet");
  }
  std::vector<Node> out;
  if (limit == 0 || from > tip_->height) {
    return out;
  }
  if (auto ok = run_.cover(from, tip_->height, tip_->blockHash); !ok) {
    return ok.error();
  }
  run_.dropBelow(from);
  const uint64_t top = from + std::min<uint64_t>(tip_->height - from, limit - 1);
  for (uint64_t h = top + 1; h-- > from;) {
    auto node = client_.fetchBlock(h);
    if (!node) {
      return failed("block " + std::to_string(h), node.error().message);
    }
    out.push_back(std::move(node.value()));
  }
  ledger::Client::SignedTip anchor;
  anchor.height = top;
  anchor.blockHash = *run_.hashAt(top);
  // Each block's records too, against its header's txRoot: a relay that dropped one (a challenge to the bank's bond)
  // would have the bank miss it, and a block's hash covers its header only.
  if (auto ok = ledger::verify::checkBlocksUnderTip(anchor, out); !ok) {
    return failed("blocks changed under the checked tip, ask again", ok.error().message);
  }
  std::reverse(out.begin(), out.end());
  return out;
}

Roe<std::pair<uint64_t, uint64_t>> ClientChainView::finalBy(uint64_t hint) {
  // Final by the chain's own rule (pp-ledger PROGRAMS § 9.3, FN007, FN009): the highest block whose `finalAt` (hashed
  // into it) is at or before the start of the checked tip's slot, never below the last block found final. A stale tip
  // only holds the bank back. The relay's height is a hint, moving it neither way: the search tries it first (none above
  // the last block found final: that block, or the tip at a start), and as `finalAt` never falls with the height, steps
  // from there in doubling steps (up toward the tip while final, down toward the last block found final while not) and
  // then halves. A right hint costs two probes; a wrong one, a few times the distance it was wrong by, all near the top
  // of what the run links anyway.
  std::map<uint64_t, uint64_t> slots;
  const auto isFinal = [&](uint64_t height) -> Roe<bool> {
    auto block = checkedBlock(height);
    if (!block) {
      return block.error();
    }
    slots[height] = block.value().slot;
    return block.value().finalAt <= tipStartS_;
  };
  const uint64_t tip = tip_->height;
  // Final: status() checked it is still under the tip. Before any is found, block 0, the pinned genesis, with slot 0:
  // final by the chain's rule from the start (nothing credited sits in it).
  uint64_t lo = finalized_;
  slots[lo] = finalizedSlot_;
  std::optional<uint64_t> hi;
  // With no block found final yet and no hint above it, from the tip down: the cost follows the gap, not the chain.
  const uint64_t start = hint > lo ? std::min(hint, tip) : (finalizedHash_.empty() ? tip : lo);
  if (start > lo) {
    auto at = isFinal(start);
    if (!at) {
      return at.error();
    }
    (at.value() ? lo : hi.emplace()) = start;
  }
  if (!hi) {
    // Up toward the tip: a relay that says too little can't hold the bank below the final block.
    for (uint64_t step = 1; lo < tip; step *= 2) {
      const uint64_t probe = lo + std::min(step, tip - lo);
      auto at = isFinal(probe);
      if (!at) {
        return at.error();
      }
      if (!at.value()) {
        hi = probe;
        break;
      }
      lo = probe;
    }
    if (!hi) {
      return std::make_pair(lo, slots.at(lo));
    }
  } else {
    // Down toward the last block found final: a relay that says too much credits nothing early.
    for (uint64_t step = 1;; step *= 2) {
      const uint64_t probe = *hi - std::min(step, *hi - lo);
      if (probe == lo) {
        break;
      }
      auto at = isFinal(probe);
      if (!at) {
        return at.error();
      }
      if (at.value()) {
        lo = probe;
        break;
      }
      hi = probe;
    }
  }
  while (*hi - lo > 1) {
    const uint64_t mid = lo + (*hi - lo) / 2;
    auto at = isFinal(mid);
    if (!at) {
      return at.error();
    }
    (at.value() ? lo : *hi) = mid;
  }
  return std::make_pair(lo, slots.at(lo));
}

Roe<ledger::Ledger::Block> ClientChainView::checkedBlock(uint64_t height) {
  if (auto ok = run_.cover(height, tip_->height, tip_->blockHash); !ok) {
    return ok.error();
  }
  auto node = client_.fetchBlock(height);
  if (!node) {
    return failed("block " + std::to_string(height), node.error().message);
  }
  ledger::Client::SignedTip anchor;
  anchor.height = height;
  anchor.blockHash = *run_.hashAt(height);
  if (auto ok = ledger::verify::checkBlocksUnderTip(anchor, {node.value()}); !ok) {
    return failed("block changed under the checked tip, ask again", ok.error().message);
  }
  return std::move(node.value().block);
}

Roe<ProvenAccount> ClientChainView::account(uint64_t id) {
  const std::string what = "account " + std::to_string(id);
  auto proof = client_.fetchAccountProof(id);
  if (!proof) {
    return failed(what, proof.error().message);
  }
  if (!tip_ || proof.value().blockId > tip_->height) {
    auto st = status();
    if (!st) {
      return st.error();
    }
    if (!st.value().stop.empty()) {
      return failed("stopped", st.value().stop);
    }
    if (proof.value().blockId > tip_->height) {
      return failed(what, "the proof is above the signed tip, ask again");
    }
  }
  // Never old state shown as current: a relay proves at its own tip, at or above the one it signs, so a proof below the
  // checked tip is one it chose to serve old (DESIGN § 2, "Proven reads for money").
  if (proof.value().blockId + PROOF_LAG_BLOCKS < tip_->height) {
    return failed(what, "the proof is at block " + std::to_string(proof.value().blockId) +
                            ", below the signed tip at " + std::to_string(tip_->height) + ": old state, ask again");
  }
  auto block = checkedBlock(proof.value().blockId);
  if (!block) {
    return block.error();
  }
  auto proven = ledger::verify::checkAccountProof(block.value(), proof.value(), id);
  if (!proven) {
    return failed(what, proven.error().message);
  }
  ProvenAccount out;
  out.block = proven.value().blockId;
  out.slot = block.value().slot;
  out.epoch = block.value().epoch;
  out.blockHash = *run_.hashAt(out.block);
  if (!proven.value().wallet) {
    return out;
  }
  out.wallet = proven.value().wallet;
  auto user = client_.fetchUserAccount(id);
  if (!user) {
    return failed(what, user.error().message);
  }
  if (ledger::AccountBuffer::attachmentHashOf(user.value().meta) != proven.value().attachmentHash) {
    return failed(what, "it changed after block " + std::to_string(out.block) + ", ask again");
  }
  out.attachment = std::move(user.value().meta);
  return out;
}

Roe<ChainConfig> ClientChainView::config() {
  if (!config_) {
    // As account(): the first read checks a tip, whose authority proof brings the config.
    auto st = status();
    if (!st) {
      return st.error();
    }
    if (!st.value().stop.empty()) {
      return failed("stopped", st.value().stop);
    }
  }
  if (!config_) {
    return RoeErrorBase("the chain's config: no tip checked yet");
  }
  return *config_;
}

SendResult ClientChainView::send(const std::string& record) {
  auto unpacked = ledger::utl::binaryUnpack<ledger::Ledger::Record>(record);
  if (!unpacked) {
    return {Sent::Refused, "not a record: " + unpacked.error().message};
  }
  auto added = client_.addTransaction(unpacked.value());
  if (added) {
    return {Sent::Taken, ""};
  }
  const auto& e = added.error();
  if (e.code == Client::E_DUPLICATE_ID) {
    return {Sent::Duplicate, e.message};
  }
  // Not answered, or not understood: the same bytes go again (a record is idempotent on the chain).
  if (Client::isRetryable(e) || e.code == Client::E_INVALID_RESPONSE || e.code == Client::E_PARSE_ERROR) {
    return {Sent::Unanswered, e.message};
  }
  const bool named = e.code == Client::E_TX_INVALID || e.code == Client::E_TX_REFUSED;
  return {Sent::Refused, e.message, named};
}

} // namespace pp::bank::chain
