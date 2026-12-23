#include "bank/chain/ClientChainView.h"

#include "ledger/chain/AccountBuffer.h"
#include "ledger/chain/ClientVerify.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/common/Utilities.h"

#include "common/Serialize.hpp"

#include <algorithm>
#include <map>
#include <sstream>
#include <utility>

namespace pp::bank::chain {

namespace {

using ledger::Client;
using Node = ledger::Ledger::ChainNode;

RoeErrorBase failed(const std::string& what, const std::string& why) {
  return RoeErrorBase(what + ": " + why);
}

/**
 * The root a block's header (so its hash) commits its records by: pp-ledger's released `pp-ledger/txroot/v1`, each
 * record packed, in order. A block's hash covers its header only, so a body is checked by this or not at all. pp-ledger
 * has no public call for it in lib-v7.1.0; its own replaces this copy when it has one.
 */
std::string txRootOf(const std::vector<ledger::Ledger::Record>& records) {
  std::ostringstream oss(std::ios::binary);
  OutputArchive ar(oss);
  for (const auto& record : records) {
    std::string packed = ledger::utl::binaryPack(record);
    ar & packed;
  }
  return ledger::utl::sha256Raw(std::string("pp-ledger/txroot/v1") + oss.str());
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
  }

  ChainStatus out;
  // Stop, don't guess (pp-ledger SERVICE_API § Following): an equivocation, or a takeover under way.
  if (s.equivocation) {
    out.stop = "the relay holds an equivocation: beacon generation " + std::to_string(s.equivocation->generation()) +
               " signed two blocks at height " + std::to_string(s.equivocation->height());
  } else if (s.certificate) {
    auto cert = trail_->acceptOutOfBand(*s.certificate);
    if (!cert) {
      out.stop = "the relay shows a certificate that does not check: " + cert.error().message;
    } else if (cert.value().generation > tip.generation && cert.value().hasCutover()) {
      out.stop = "a takeover under way: beacon generation " + std::to_string(cert.value().generation) +
                 " is certified, cutover at block " + std::to_string(cert.value().cutoverHeight);
    }
  }
  if (!out.stop.empty()) {
    // Nothing moves across a stop: the tip stays the last one checked.
    out.tip = tip_ ? tip_->height : 0;
    out.finalized = finalized_;
    out.finalizedSlot = finalizedSlot_;
    return out;
  }
  if (auto ok = trail_->verifyTip(tip); !ok) {
    trail_.reset();
    return failed("signed tip", ok.error().message);
  }
  tip_ = tip;
  if (config) {
    config_ = std::move(config);
    tipStartS_ = *tipStartS;
  }
  auto final = finalBy(std::min(s.finalizedHeight.value_or(0), tip.height));
  if (!final) {
    return final.error();
  }
  finalized_ = final.value().first;
  finalizedSlot_ = final.value().second;
  out.tip = tip.height;
  out.finalized = finalized_;
  out.finalizedSlot = finalizedSlot_;
  return out;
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
  if (auto ok = ledger::verify::checkBlocksUnderTip(anchor, out); !ok) {
    return failed("blocks changed under the checked tip, ask again", ok.error().message);
  }
  // The records too: a relay that dropped one (a challenge to the bank's bond) would have the bank miss it.
  for (const auto& node : out) {
    if (txRootOf(node.block.records) != node.block.txRoot) {
      return failed("block " + std::to_string(node.block.index), "its records are not the ones its header commits");
    }
  }
  std::reverse(out.begin(), out.end());
  return out;
}

Roe<std::pair<uint64_t, uint64_t>> ClientChainView::finalBy(uint64_t said) {
  // Final by the chain's own rule (pp-ledger PROGRAMS § 9.3, FN007), the relay's word only lowering it: the highest
  // block at most `said` whose `finalAt` (hashed into it) is at or before the start of the checked tip's slot. A stale
  // tip only holds the bank back. `finalAt` never falls with the height, so on a miss the search steps down from `said`
  // in doubling steps (never below the last height found final, while it still is) and then halves: what it links
  // under the tip stays near the top, a few times the distance the relay was wrong by, however long the chain.
  std::map<uint64_t, uint64_t> slots;
  const auto isFinal = [&](uint64_t height) -> Roe<bool> {
    auto block = checkedBlock(height);
    if (!block) {
      return block.error();
    }
    slots[height] = block.value().slot;
    return block.value().finalAt <= tipStartS_;
  };
  auto top = isFinal(said);
  if (!top) {
    return top.error();
  }
  if (top.value()) {
    return std::make_pair(said, slots.at(said));
  }
  uint64_t floor = 0;
  bool floorFinal = false;
  if (finalized_ > 0 && finalized_ < said) {
    auto known = isFinal(finalized_);
    if (!known) {
      return known.error();
    }
    if (known.value()) {
      floor = finalized_;
      floorFinal = true;
    }
  }
  uint64_t hi = said; // not final
  uint64_t lo = 0;
  for (uint64_t step = 1;; step *= 2) {
    const uint64_t probe = hi - std::min(step, hi - floor);
    if (probe == floor && floorFinal) {
      lo = floor;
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
    if (probe == 0) {
      return RoeErrorBase("status: no block is final under the signed tip");
    }
    hi = probe;
  }
  while (hi - lo > 1) {
    const uint64_t mid = lo + (hi - lo) / 2;
    auto at = isFinal(mid);
    if (!at) {
      return at.error();
    }
    (at.value() ? lo : hi) = mid;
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
  return {Sent::Refused, e.message};
}

} // namespace pp::bank::chain
