#include "bank/chain/ClientChainView.h"

#include "ledger/chain/AccountBuffer.h"
#include "ledger/chain/ClientVerify.h"
#include "ledger/common/BinaryPack.hpp"

#include <algorithm>
#include <variant>

namespace pp::bank::chain {

namespace {

using ledger::Client;
using Node = ledger::Ledger::ChainNode;

RoeErrorBase failed(const std::string& what, const std::string& why) {
  return RoeErrorBase(what + ": " + why);
}

/**
 * The config at `epoch`, from block 0 and the config updates in `proof` (which authorityAt checked, each signed by
 * the admin set in force): an update binds from the epoch after its block's (pp-ledger WIRE_SCHEMA § Config updates).
 * Until pp-ledger's AuthorityTrail keeps the config itself, the bank replays it here.
 */
Roe<ChainConfig> configFrom(const Node& genesis, const Client::AuthorityProof& proof, uint64_t epoch) {
  const auto metaOf = [](const ledger::Ledger::Record& record) -> Roe<ledger::GenesisAccountMeta> {
    auto typed = record.decode();
    if (!typed) {
      return RoeErrorBase(typed.error().message);
    }
    std::string bytes;
    if (const auto* tx = std::get_if<ledger::Ledger::TxGenesis>(&typed.value())) {
      bytes = tx->meta;
    } else if (const auto* update = std::get_if<ledger::Ledger::TxConfig>(&typed.value())) {
      bytes = update->meta;
    } else {
      return RoeErrorBase("not a genesis or a config update");
    }
    ledger::GenesisAccountMeta meta;
    if (!meta.ltsFromString(bytes)) {
      return RoeErrorBase("its config does not read");
    }
    return meta;
  };
  if (genesis.block.records.empty()) {
    return failed("block 0", "no genesis record");
  }
  auto first = metaOf(genesis.block.records.front());
  if (!first) {
    return failed("block 0", first.error().message);
  }
  ChainConfig out;
  out.inForce = first.value().config;
  for (const auto& step : proof.steps) {
    if (step.record.type != ledger::Ledger::T_CONFIG) {
      continue;
    }
    auto update = metaOf(step.record);
    if (!update) {
      return failed("the config update in block " + std::to_string(step.blockId), update.error().message);
    }
    if (step.epoch + 1 <= epoch) {
      out.inForce = std::move(update.value().config);
      out.pending.reset();
    } else {
      out.pending = ledger::PendingChainConfig{step.epoch + 1, std::move(update.value().config)};
    }
  }
  return out;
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
    auto config = configFrom(*genesis_, proof.value(), tipBlock.value().block.epoch);
    if (!config) {
      return config.error();
    }
    trail_.reset();
    trail_.emplace(std::move(trail.value()));
    config_ = std::move(config.value());
  }

  ChainStatus out;
  out.finalitySeconds = s.finalitySeconds;
  out.nowSec = s.currentTimestamp;
  out.slot = s.currentSlot;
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
    return out;
  }
  if (auto ok = trail_->verifyTip(tip); !ok) {
    trail_.reset();
    return failed("signed tip", ok.error().message);
  }
  tip_ = tip;
  finalized_ = std::min(s.finalizedHeight.value_or(0), tip.height);
  out.tip = tip.height;
  out.finalized = finalized_;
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
  std::reverse(out.begin(), out.end());
  return out;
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
