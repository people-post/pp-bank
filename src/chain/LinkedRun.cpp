#include "bank/chain/LinkedRun.h"

#include "ledger/chain/ClientVerify.h"

namespace pp::bank::chain {

LinkedRun::LinkedRun(Fetch fetch) : fetch_(std::move(fetch)) {}

Roe<LinkedRun::Walk> LinkedRun::walk(uint64_t top, const std::string& topHash, uint64_t floor) const {
  // Each block checked as it is read (its hash recomputed, the one the block above names, its records the ones its
  // header commits) and only its two hashes kept: a long walk holds about 200 bytes a block, never the blocks.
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
    ledger::Client::SignedTip anchor;
    anchor.height = h;
    anchor.blockHash = want;
    if (auto ok = ledger::verify::checkBlocksUnderTip(anchor, {node.value()}); !ok) {
      return RoeErrorBase(ok.error().message);
    }
    want = node.value().block.previousHash;
    w.links.emplace_back(h, Link{node.value().hash, want});
    if (h == 0) {
      break;
    }
    --h;
  }
  return w;
}

void LinkedRun::keep(const std::vector<std::pair<uint64_t, Link>>& links) {
  for (const auto& [height, link] : links) {
    links_[height] = link;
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
    const uint64_t joinedAt = tipHeight - down.value().links.size();
    links_.erase(links_.upper_bound(joinedAt), links_.end());
  } else {
    links_.clear();
  }
  keep(down.value().links);
  const auto lowest = links_.begin();
  if (lowest->first <= from) {
    return {};
  }
  auto below = walk(lowest->first - 1, lowest->second.previous, from);
  if (!below) {
    return below.error();
  }
  keep(below.value().links);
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
