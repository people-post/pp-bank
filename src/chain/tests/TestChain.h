#ifndef PP_BANK_CHAIN_TESTS_TESTCHAIN_H
#define PP_BANK_CHAIN_TESTS_TESTCHAIN_H

// A chain for the chain tests: blocks hashed as pp-ledger's ChainNode says (SHA-256 of the header), and a scripted
// ChainView over it whose status the test sets.

#include "bank/chain/ChainView.h"

#include "ledger/chain/Types.h"
#include "ledger/program/Bond.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Bytes.h"
#include "ledger/program/Series.h"
#include "ledger/program/Vault.h"

#include "ledger/common/BinaryPack.hpp"
#include "ledger/common/Utilities.h"

#include <map>
#include <string>
#include <vector>

namespace pp::bank::chain::test_chain {

using Node = ledger::Ledger::ChainNode;

class TestChain {
public:
  explicit TestChain(uint64_t height) { grow(height); }

  /** Adds blocks up to `height`, the next one holding `records`. */
  void grow(uint64_t height, std::vector<ledger::Ledger::Record> records = {}, uint64_t salt = 0) {
    for (uint64_t h = blocks_.empty() ? 0 : blocks_.rbegin()->first + 1; h <= height; ++h) {
      Node node;
      node.block.index = h;
      node.block.timestamp = static_cast<int64_t>(1000 + h + salt * 7);
      node.block.slot = h + salt;
      node.block.previousHash = h == 0 ? std::string(32, '\0') : blocks_.at(h - 1).hash;
      node.block.records = std::move(records);
      records.clear();
      node.hash = ledger::utl::sha256Raw(node.block.headerToString());
      blocks_[h] = node;
    }
  }
  /** Drops the blocks above `kept` and makes others in their place, up to `height`. */
  void rewind(uint64_t kept, uint64_t height) {
    blocks_.erase(blocks_.upper_bound(kept), blocks_.end());
    grow(height, {}, 1);
  }
  uint64_t tip() const { return blocks_.rbegin()->first; }
  const Node& at(uint64_t h) const { return blocks_.at(h); }
  Node& at(uint64_t h) { return blocks_.at(h); }

private:
  std::map<uint64_t, Node> blocks_;
};

/** A program call record, as a block holds it once run. */
inline ledger::Ledger::Record programCall(uint64_t from, uint64_t to, uint16_t method, std::vector<uint64_t> newIds,
                                          uint8_t outcome = ledger::Ledger::TxProgramCall::OUTCOME_OK) {
  ledger::Ledger::TxProgramCall call;
  call.fromWalletId = from;
  call.toWalletId = to;
  call.method = method;
  call.newAccountIds = std::move(newIds);
  call.outcome = outcome;
  ledger::Ledger::Record record;
  record.type = ledger::Ledger::T_PROGRAM_CALL;
  record.data = ledger::utl::binaryPack(call);
  return record;
}

/** The chain as the test says: its blocks, and the status it sets. */
class ScriptedView final : public ChainView {
public:
  explicit ScriptedView(TestChain& chain) : chain_(chain) {}

  ChainStatus state;

  Roe<ChainStatus> status() override { return state; }
  Roe<std::vector<Node>> blocks(uint64_t from, size_t limit) override {
    std::vector<Node> out;
    for (uint64_t h = from; h <= state.tip && h <= chain_.tip() && out.size() < limit; ++h) {
      out.push_back(chain_.at(h));
    }
    return out;
  }
  Roe<ProvenAccount> account(uint64_t id) override {
    const auto it = accounts.find(id);
    if (it == accounts.end()) {
      return ProvenAccount{};
    }
    return it->second;
  }
  SendResult send(const std::string& record) override {
    sent.push_back(record);
    return {Sent::Taken, ""};
  }

  std::map<uint64_t, ProvenAccount> accounts;
  std::vector<std::string> sent;

private:
  TestChain& chain_;
};

/** The genesis account as proven, its config's slot duration and finality (and a change pending). */
inline ProvenAccount genesisWith(uint64_t slotDuration, uint64_t finalitySeconds,
                                 std::optional<uint64_t> pending = {}) {
  ledger::GenesisAccountMeta meta;
  meta.config.slotDuration = slotDuration;
  meta.config.finalitySeconds = finalitySeconds;
  // What a record needs (Records.h): the network, a window, fees by size.
  meta.config.networkId = "testnet";
  meta.config.maxValidationTimespanSeconds = 3600;
  meta.config.maxCustomMetaSize = 4096;
  meta.config.minFeeCoefficients = {1, 1, 1};
  if (pending) {
    meta.hasPending = true;
    meta.pending.activationEpoch = 9;
    meta.pending.config = meta.config;
    meta.pending.config.finalitySeconds = *pending;
  }
  ProvenAccount account;
  account.wallet = ledger::Wallet{};
  account.attachment = meta.ltsToString();
  return account;
}

/** A vault as proven at `slot`, its storage as pp-ledger's WIRE_SCHEMA lays it out (§ Programs: the vault). */
inline ProvenAccount vaultWith(const std::vector<ledger::program::vault::Deposit>& deposits, uint64_t slot,
                               uint32_t kept = 16, uint64_t held = 0) {
  namespace vault = ledger::program::vault;
  vault::Terms terms;
  terms.owner = 3;
  terms.series = 4;
  terms.bond = 5;
  terms.seriesTerms = std::string(32, 's');
  terms.depositsKept = kept;
  terms.payoutsKept = kept;
  terms.minDeposit = 100;
  vault::State state;
  state.deposits = deposits.size();
  ledger::ProgramAccount account;
  account.program = ledger::program::BuiltIn::VAULT;
  account.terms = terms.encode();
  account.capacity = 1 << 20;
  account.held = held;
  account.storage["state"] = state.encode();
  std::string ring(static_cast<size_t>(kept) * vault::Deposit::BYTES, '\0');
  for (size_t n = 0; n < deposits.size(); ++n) {
    ring.replace((n % kept) * vault::Deposit::BYTES, vault::Deposit::BYTES, deposits[n].encode());
  }
  account.storage["deposits"] = ring;
  ProvenAccount proven;
  proven.block = slot;
  proven.slot = slot;
  proven.wallet = ledger::Wallet{};
  proven.attachment = account.ltsToString();
  return proven;
}

/** The bond the test series names. */
constexpr uint64_t BOND = 11;
/** The test series' owner: the bank's ledger account. */
constexpr uint64_t LEDGER_ACCOUNT = 1'000'123;

/** The test book's series: periods of 100 slots, a bond and the vault; on time far into the future unless set. */
inline ledger::program::series::Terms seriesTerms(uint64_t vaultId, uint64_t deadlineSlots = 1'000'000) {
  ledger::program::series::Terms t;
  t.owner = LEDGER_ACCOUNT;
  t.startSlot = 0;
  t.periodSlots = 100;
  t.deadlineSlots = deadlineSlots;
  t.graceSlots = 50;
  t.kept = 16;
  t.domain = "pp-bank";
  t.bond = BOND;
  t.lateFee = 100;
  t.vault = vaultId;
  return t;
}

/** A series as proven at `slot`, its storage as pp-ledger's WIRE_SCHEMA lays it out (§ Programs: the series). */
inline ProvenAccount seriesWith(const ledger::program::series::Terms& terms, uint64_t next,
                                const std::vector<ledger::program::series::Kept>& kept, uint64_t slot) {
  ledger::ProgramAccount account;
  account.program = ledger::program::BuiltIn::SERIES;
  account.terms = terms.encode();
  account.capacity = 1 << 20;
  ledger::program::Writer state;
  state.u64(next).u8(0).u64(0);
  account.storage["state"] = state.take();
  std::string ring(static_cast<size_t>(terms.kept) * ledger::program::series::Kept::BYTES, '\0');
  for (const ledger::program::series::Kept& k : kept) {
    ring.replace((k.period % terms.kept) * ledger::program::series::Kept::BYTES, ledger::program::series::Kept::BYTES,
                 k.encode());
  }
  account.storage["ring"] = ring;
  ProvenAccount proven;
  proven.block = slot;
  proven.slot = slot;
  proven.wallet = ledger::Wallet{};
  proven.attachment = account.ltsToString();
  return proven;
}

/** An open bond as proven, holding `held`. */
inline ProvenAccount bondWith(uint64_t held) {
  ledger::ProgramAccount account;
  account.program = ledger::program::BuiltIn::BOND;
  account.capacity = 1 << 10;
  account.held = held;
  account.storage["state"] = ledger::program::bond::State{}.encode();
  ProvenAccount proven;
  proven.wallet = ledger::Wallet{};
  proven.attachment = account.ltsToString();
  return proven;
}

/** An account as proven, `publicKey` its one key. */
inline ProvenAccount keyedBy(const std::string& publicKey) {
  ProvenAccount proven;
  proven.wallet = ledger::Wallet{};
  proven.wallet->publicKeys = {publicKey};
  proven.wallet->minSignatures = 1;
  return proven;
}

} // namespace pp::bank::chain::test_chain

#endif
