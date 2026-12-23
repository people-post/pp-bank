#ifndef PP_BANK_CHAIN_TESTS_TESTCHAIN_H
#define PP_BANK_CHAIN_TESTS_TESTCHAIN_H

// A chain for the chain tests: blocks hashed as pp-ledger's ChainNode says (SHA-256 of the header), their records
// committed by its released `pp-ledger/txroot/v1` (the fixture builds well-formed blocks; the bank's code never
// computes either: pp-ledger's checks do), and a scripted ChainView over it whose status the test sets.

#include "bank/chain/ChainView.h"

#include "crypto/MlDsa.h"
#include "ledger/chain/Types.h"
#include "ledger/ledger/AccountIds.h"
#include "ledger/program/Bond.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Bytes.h"
#include "ledger/program/Series.h"
#include "ledger/program/Vault.h"

#include "ledger/common/BinaryPack.hpp"
#include "ledger/common/Utilities.h"

#include "common/Serialize.hpp"

#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace pp::bank::chain::test_chain {

using Node = ledger::Ledger::ChainNode;

/** pp-ledger's `pp-ledger/txroot/v1`: each record packed, in order. */
inline std::string txRootOf(const std::vector<ledger::Ledger::Record>& records) {
  std::ostringstream oss(std::ios::binary);
  OutputArchive ar(oss);
  for (const auto& record : records) {
    std::string packed = ledger::utl::binaryPack(record);
    ar & packed;
  }
  return ledger::utl::sha256Raw(std::string("pp-ledger/txroot/v1") + oss.str());
}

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
      node.block.txRoot = txRootOf(node.block.records);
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

/**
 * A program call record, as a block holds it once run: run, its effects create the accounts `made` (by default
 * every id it names).
 */
inline ledger::Ledger::Record programCall(uint64_t from, uint64_t to, uint16_t method, std::vector<uint64_t> newIds,
                                          uint8_t outcome = ledger::Ledger::TxProgramCall::OUTCOME_OK,
                                          std::optional<std::vector<uint64_t>> made = std::nullopt) {
  ledger::Ledger::TxProgramCall call;
  call.fromWalletId = from;
  call.toWalletId = to;
  call.method = method;
  call.newAccountIds = std::move(newIds);
  call.outcome = outcome;
  if (outcome == ledger::Ledger::TxProgramCall::OUTCOME_OK) {
    ledger::Ledger::ProgramEffects effects;
    for (uint64_t id : made.value_or(call.newAccountIds)) {
      ledger::Ledger::ProgramEffects::Account account;
      account.id = id;
      account.created = "made";
      effects.accounts.push_back(std::move(account));
    }
    call.effects = ledger::utl::binaryPack(effects);
  }
  ledger::Ledger::Record record;
  record.type = ledger::Ledger::T_PROGRAM_CALL;
  record.data = ledger::utl::binaryPack(call);
  return record;
}

/** The chain as the test says: its blocks, and the status it sets. */
class ScriptedView final : public ChainView {
public:
  explicit ScriptedView(TestChain& chain) : chain_(chain) {}

  /** Every block final unless a test says (`finalized`, `finalizedSlot`). */
  ChainStatus state{0, 0, std::numeric_limits<uint64_t>::max(), {}};

  Roe<ChainStatus> status() override { return state; }
  Roe<std::vector<Node>> blocks(uint64_t from, size_t limit) override {
    std::vector<Node> out;
    for (uint64_t h = from; h <= state.tip && h <= chain_.tip() && out.size() < limit; ++h) {
      out.push_back(chain_.at(h));
    }
    return out;
  }
  Roe<ChainConfig> config() override { return chainConfig; }
  Roe<ProvenAccount> account(uint64_t id) override {
    const auto it = accounts.find(id);
    if (it == accounts.end()) {
      return ProvenAccount{};
    }
    ProvenAccount out = it->second;
    if (out.block <= chain_.tip()) {
      out.blockHash = chain_.at(out.block).hash;
    }
    return out;
  }
  SendResult send(const std::string& record) override {
    sent.push_back(record);
    return answer;
  }

  /** What a send is answered: taken unless a test says. */
  SendResult answer{Sent::Taken, "", false};
  ChainConfig chainConfig;
  std::map<uint64_t, ProvenAccount> accounts;
  std::vector<std::string> sent;

private:
  TestChain& chain_;
};

/** The chain's config: its slot duration and finality (and a change pending). */
inline ChainConfig chainWith(uint64_t slotDuration, uint64_t finalitySeconds, std::optional<uint64_t> pending = {}) {
  ChainConfig out;
  out.inForce.slotDuration = slotDuration;
  out.inForce.finalitySeconds = finalitySeconds;
  // What a record needs (Records.h): the network, a window, fees by size.
  out.inForce.networkId = "testnet";
  out.inForce.maxValidationTimespanSeconds = 3600;
  out.inForce.maxCustomMetaSize = 1 << 20; // a new network's default: a withdrawal carries two signatures and a key
  out.inForce.minFeeCoefficients = {1, 1, 1};
  if (pending) {
    ledger::PendingChainConfig update{9, out.inForce};
    update.config.finalitySeconds = *pending;
    out.pending = std::move(update);
  }
  return out;
}

/** The test chain's config renewing daily (the checkpoint's least age), so that a program account's rent counts. */
inline ChainConfig chainRenewingDaily(uint64_t slotDuration, uint64_t finalitySeconds) {
  ChainConfig out = chainWith(slotDuration, finalitySeconds);
  out.inForce.checkpoint.minAgeSeconds = 24 * 3600;
  return out;
}

/** The test book's series (the engine tests' `SERIES`), its bond, and its owner: the bank's ledger account. */
constexpr uint64_t TEST_SERIES = 7;
constexpr uint64_t BOND = 11;
constexpr uint64_t LEDGER_ACCOUNT = 1'000'123;

/** A vault as the tests make it: its deposits and payouts, numbered from 0, proven at `slot`. */
struct VaultSpec {
  std::vector<ledger::program::vault::Deposit> deposits;
  uint64_t slot{0};
  uint32_t kept{16};
  uint64_t held{0};
  std::vector<ledger::program::vault::Payout> payouts;
  ledger::program::vault::Phase phase{ledger::program::vault::Phase::Open};
  /** Once drained or closed: the first deposit the final commitment doesn't count. */
  uint64_t refundFrom{0};
};

/** What a program account the tests make holds above its `held` for rent: years of it at the test genesis. */
constexpr int64_t RENT_AHEAD = 1'000'000'000'000;

/** A program account's balances: `held` and its rent ahead in the native token. */
inline ledger::Wallet fundedWallet(uint64_t held, int64_t rent = RENT_AHEAD) {
  ledger::Wallet wallet;
  wallet.mBalances[ledger::AccountIds::ID_GENESIS] = static_cast<int64_t>(held) + rent;
  return wallet;
}

/** The vault, its storage as pp-ledger's WIRE_SCHEMA lays it out (§ Programs: the vault). */
inline ProvenAccount vaultOf(const VaultSpec& spec) {
  namespace vault = ledger::program::vault;
  vault::Terms terms;
  terms.owner = LEDGER_ACCOUNT;
  terms.series = TEST_SERIES;
  terms.bond = BOND;
  terms.seriesTerms = std::string(32, 's');
  terms.depositsKept = spec.kept;
  terms.payoutsKept = spec.kept;
  terms.minDeposit = 100;
  vault::State state;
  state.deposits = spec.deposits.size();
  state.payouts = spec.payouts.size();
  state.phase = spec.phase;
  state.refundFrom = spec.refundFrom;
  ledger::ProgramAccount account;
  account.program = ledger::program::BuiltIn::VAULT;
  account.terms = terms.encode();
  account.capacity = 1 << 16;
  account.held = spec.held;
  account.storage["state"] = state.encode();
  std::string deposits(static_cast<size_t>(spec.kept) * vault::Deposit::BYTES, '\0');
  for (size_t n = 0; n < spec.deposits.size(); ++n) {
    deposits.replace((n % spec.kept) * vault::Deposit::BYTES, vault::Deposit::BYTES, spec.deposits[n].encode());
  }
  account.storage["deposits"] = deposits;
  if (!spec.payouts.empty()) {
    std::string payouts(static_cast<size_t>(spec.kept) * vault::Payout::BYTES, '\0');
    for (size_t n = 0; n < spec.payouts.size(); ++n) {
      payouts.replace((n % spec.kept) * vault::Payout::BYTES, vault::Payout::BYTES, spec.payouts[n].encode());
    }
    account.storage["payouts"] = payouts;
  }
  ProvenAccount proven;
  proven.block = spec.slot;
  proven.slot = spec.slot;
  proven.wallet = fundedWallet(spec.held);
  proven.attachment = account.ltsToString();
  return proven;
}

/** A vault with `deposits` and no payouts. */
inline ProvenAccount vaultWith(const std::vector<ledger::program::vault::Deposit>& deposits, uint64_t slot,
                               uint32_t kept = 16, uint64_t held = 0) {
  return vaultOf(VaultSpec{deposits, slot, kept, held, {}, ledger::program::vault::Phase::Open});
}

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

/**
 * A series as proven at `slot`, its storage as pp-ledger's WIRE_SCHEMA lays it out (§ Programs: the series); `ended`
 * once its final commitment is in.
 */
inline ProvenAccount seriesWith(const ledger::program::series::Terms& terms, uint64_t next,
                                const std::vector<ledger::program::series::Kept>& kept, uint64_t slot,
                                bool ended = false) {
  ledger::ProgramAccount account;
  account.program = ledger::program::BuiltIn::SERIES;
  account.terms = terms.encode();
  account.capacity = 1 << 16;
  ledger::program::Writer state;
  state.u64(next).u8(ended ? 1 : 0).u64(0);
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
  proven.wallet = fundedWallet(0);
  proven.attachment = account.ltsToString();
  return proven;
}

/** An open bond as proven, holding `held`: its check window, and the periods with a timely challenge open. */
inline ProvenAccount bondWith(uint64_t held, uint64_t checkWindowSlots = 0, const std::vector<uint64_t>& timely = {}) {
  namespace bond = ledger::program::bond;
  auto key = crypto::MlDsa::GenerateKeyPairFromSeed(crypto::ByteVector(32, 0x77));
  bond::Terms terms;
  terms.owner = LEDGER_ACCOUNT;
  terms.series = TEST_SERIES;
  terms.keys = {std::string(key->public_key.begin(), key->public_key.end())};
  terms.checkWindowSlots = checkWindowSlots;
  terms.seriesTerms = std::string(32, 's');
  terms.timelyPeriods = 8;
  ledger::ProgramAccount account;
  account.program = ledger::program::BuiltIn::BOND;
  account.terms = terms.encode();
  account.capacity = 1 << 12;
  account.held = held;
  account.storage["state"] = bond::State{}.encode();
  if (!timely.empty()) {
    auto open = bond::Timely::read(account, terms.timelyPeriods).value();
    for (const uint64_t period : timely) {
      open.open(period);
    }
    account.storage["timely"] = open.encode();
  }
  ProvenAccount proven;
  proven.wallet = fundedWallet(held);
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
