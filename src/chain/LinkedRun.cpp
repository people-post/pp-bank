#include "bank/chain/LinkedRun.h"

#include "ledger/chain/ClientVerify.h"

namespace pp::bank::chain {

LinkedRun::LinkedRun(Fetch fetch) : fetch_(std::move(fetch)) {}

Roe<LinkedRun::Walk> LinkedRun::walk(uint64_t top, const std::string& topHash, uint64_t floor) const {
  Walk w;
  uint64_t h = top;
  std::string want = topHash;
  for (;;) {
    if (const auto it = links_.find(h); it != links_.end() && it->second.hash == want) {
      w.joined = true;
      break;
    }
    if (h < floor) {
      break;
    }
    auto node = fetch_(h);
    if (!node) {
      return RoeErrorBase("block " + std::to_string(h) + ": " + node.error().message);
    }
    want = node.value().block.previousHash;
    w.nodes.push_back(std::move(node.value()));
    if (h == 0) {
      break;
    }
    --h;
  }
  if (!w.nodes.empty()) {
    // Each hash recomputed from its block, each linked to the next, the first the one asked for. The lowest one's
    // previousHash is what joined the run, and its hash covers it.
    ledger::Client::SignedTip anchor;
    anchor.height = top;
    anchor.blockHash = topHash;
    if (auto ok = ledger::verify::checkBlocksUnderTip(anchor, w.nodes); !ok) {
      return RoeErrorBase(ok.error().message);
    }
  }
  return w;
}

void LinkedRun::keep(const std::vector<Node>& nodes) {
  for (const auto& node : nodes) {
    links_[node.block.index] = Link{node.hash, node.block.previousHash};
  }
}

Roe<void> LinkedRun::cover(uint64_t from, uint64_t tipHeight, const std::string& tipHash) {
  if (from > tipHeight) {
    return RoeErrorBase("block " + std::to_string(from) + " is above the tip");
  }
  auto down = walk(tipHeight, tipHash, from);
  if (!down) {
    return down.error();
  }
  if (down.value().joined) {
    // Joined at the height below what was read: what the run held above it was another chain's.
    const uint64_t joinedAt = tipHeight - down.value().nodes.size();
    links_.erase(links_.upper_bound(joinedAt), links_.end());
  } else {
    links_.clear();
  }
  keep(down.value().nodes);
  const auto lowest = links_.begin();
  if (lowest->first <= from) {
    return {};
  }
  auto below = walk(lowest->first - 1, lowest->second.previous, from);
  if (!below) {
    return below.error();
  }
  keep(below.value().nodes);
  return {};
}

std::optional<std::string> LinkedRun::hashAt(uint64_t height) const {
  const auto it = links_.find(height);
  return it == links_.end() ? std::nullopt : std::optional<std::string>(it->second.hash);
}

void LinkedRun::dropBelow(uint64_t height) {
  links_.erase(links_.begin(), links_.lower_bound(height));
}

std::optional<std::pair<uint64_t, uint64_t>> LinkedRun::span() const {
  if (links_.empty()) {
    return std::nullopt;
  }
  return std::make_pair(links_.begin()->first, links_.rbegin()->first);
}

} // namespace pp::bank::chain
