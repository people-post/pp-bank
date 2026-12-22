#include "bank/host/DataFolder.h"

#include "bank/contract/Account.h"
#include "bank/engine/Journal.h"

#include "amp/link/PeerId.h"
#include "common/AtomicFileWrite.h"
#include "core/product/os/OsDirLock.h"
#include "crypto/MlDsa.h"
#include "crypto/SodiumUtil.h"

#include <sodium.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

namespace pp::bank::host {

namespace {

namespace fs = std::filesystem;

constexpr size_t SEED_BYTES = 32;

/** The seed in `path` (hex), or nothing when there is no file; an error for a file that isn't one. */
Roe<std::optional<std::string>> readSeed(const fs::path& path) {
  std::error_code ec;
  if (!fs::exists(path, ec)) {
    return std::optional<std::string>();
  }
  std::ifstream in(path, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  std::string hex = text.str();
  while (!hex.empty() && (hex.back() == '\n' || hex.back() == '\r' || hex.back() == ' ')) {
    hex.pop_back();
  }
  auto bytes = crypto::HexToBytes(hex);
  if (!bytes || bytes->size() != SEED_BYTES) {
    return Error(path.string() + " is not a 32-byte seed in hex");
  }
  return std::optional<std::string>(std::string(bytes->begin(), bytes->end()));
}

Roe<std::string> makeSeed(const fs::path& path) {
  crypto::EnsureSodiumInit();
  crypto::ByteVector bytes(SEED_BYTES);
  randombytes_buf(bytes.data(), bytes.size());
  if (auto written = AtomicFileWrite::Write(path.string(), crypto::BytesToHex(bytes) + "\n"); !written) {
    return Error("can't write " + path.string() + ": " + written.error().message);
  }
  return std::string(bytes.begin(), bytes.end());
}

Roe<crypto::MlDsaKeyPair> keyPairOf(const std::string& seed) {
  return crypto::MlDsa::GenerateKeyPairFromSeed(crypto::ByteVector(seed.begin(), seed.end()));
}

} // namespace

DataFolder::~DataFolder() = default;

Roe<std::unique_ptr<DataFolder>> DataFolder::open(const std::string& dir) {
  std::error_code ec;
  fs::create_directories(fs::path(dir) / "keys", ec);
  if (ec) {
    return Error("the data folder " + dir + ": " + ec.message());
  }
  // The seeds' folder is the owner's alone (each seed file is too, AtomicFileWrite).
  fs::permissions(fs::path(dir) / "keys", fs::perms::owner_all, fs::perm_options::replace, ec);
  if (ec) {
    return Error("the data folder's keys: " + ec.message());
  }
  auto lock = core::os::OsDirLock::Acquire((fs::path(dir) / "pp-bank.lock").string());
  if (!lock) {
    return Error("the data folder " + dir + " is in use: " + lock.error().message);
  }
  std::unique_ptr<DataFolder> folder(new DataFolder());
  folder->dir_ = dir;
  folder->lock_ = std::move(lock.value());
  const bool journalExists = fs::exists(folder->journalPath(), ec);
  for (auto [name, out] : {std::pair<const char*, std::string*>{"transport", &folder->seeds_.transport},
                           {"receipt", &folder->seeds_.receipt},
                           {"account", &folder->seeds_.account}}) {
    const fs::path path = fs::path(dir) / "keys" / (std::string(name) + ".seed");
    auto seed = readSeed(path);
    if (!seed) {
      return seed.error();
    }
    if (seed.value()) {
      *out = std::move(*seed.value());
      continue;
    }
    if (journalExists) {
      return Error(path.string() + " is missing, and the journal names its key: restore it");
    }
    auto made = makeSeed(path);
    if (!made) {
      return made.error();
    }
    *out = std::move(made.value());
  }
  return folder;
}

std::string DataFolder::journalPath() const {
  return (fs::path(dir_) / "journal.sqlite").string();
}

Roe<std::string> audienceOf(const std::string& transportSeed) {
  auto pair = keyPairOf(transportSeed);
  if (!pair) {
    return Error("the transport key: " + pair.error().message);
  }
  return amp::PeerIdFromIdentityKey(pair->public_key);
}

Roe<std::unique_ptr<engine::Bank>> openBank(const HostConfig& config, const DataFolder& folder) {
  const auto& seeds = folder.seeds();
  auto audience = audienceOf(seeds.transport);
  if (!audience) {
    return audience.error();
  }
  auto receipt = keyPairOf(seeds.receipt);
  if (!receipt) {
    return Error("the receipt key: " + receipt.error().message);
  }
  const auto& s = config.book;
  auto account = keyPairOf(contract::accountKeySeed(seeds.account, s.series));
  if (!account) {
    return Error("the bank's account key: " + account.error().message);
  }

  ledger::program::series::Terms terms;
  terms.startSlot = s.startSlot;
  terms.periodSlots = s.periodSlots;
  terms.deadlineSlots = s.deadlineSlots;
  terms.graceSlots = s.graceSlots;
  // The bank's own leaf opens in the series' first period, so the book is the same at every start.
  engine::BookConfig book{
      s.series,
      s.vault,
      s.fees,
      s.cap,
      contract::AccountId::ofKey(std::string(account->public_key.begin(), account->public_key.end())),
      contract::accountState(seeds.account, s.series, 0),
      0};

  engine::BankConfig bank;
  bank.audience = audience.value();
  bank.receiptPublicKey.assign(receipt->public_key.begin(), receipt->public_key.end());
  bank.receiptSecretKey.assign(receipt->secret_key.begin(), receipt->secret_key.end());
  bank.network = config.network;
  const auto seconds = [&](uint64_t slots) { return slots * s.clock.slotMs / 1000; };
  bank.periodS = seconds(s.periodSlots);
  bank.deadlineS = seconds(s.deadlineSlots);
  bank.graceS = seconds(s.graceSlots);
  bank.leastDeposit = s.leastDeposit;
  bank.provider = s.provider;

  auto journal = engine::Journal::open(folder.journalPath());
  if (!journal) {
    return Error("the journal: " + journal.error().message);
  }
  auto opened = engine::Bank::open(std::move(bank), engine::Book(book, engine::Periods(terms, s.clock)),
                                   std::move(journal.value()));
  if (!opened) {
    return Error(opened.error().message);
  }
  return std::move(opened.value());
}

} // namespace pp::bank::host
