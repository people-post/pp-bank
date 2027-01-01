#include "bank/host/DataFolder.h"

#include "bank/contract/Account.h"
#include "bank/engine/Journal.h"

#include "amp/link/PeerId.h"
#include "common/AtomicFileWrite.h"
#include "core/product/os/OsDirLock.h"
#include "crypto/MlDsa.h"
#include "crypto/Secret.h"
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

/** Whether `path` exists; an error when the system can't say (a permission or I/O error is never "missing"). */
Roe<bool> present(const fs::path& path) {
  std::error_code ec;
  const bool exists = fs::exists(path, ec);
  if (ec) {
    return Error("can't check " + path.string() + ": " + ec.message());
  }
  return exists;
}

/** The seed in `path` (hex), or nothing when there is no file; an error for a file that isn't one. */
Roe<std::optional<std::string>> readSeed(const fs::path& path) {
  auto exists = present(path);
  if (!exists) {
    return exists.error();
  }
  if (!exists.value()) {
    return std::optional<std::string>();
  }
#ifndef _WIN32
  // As ssh does with a private key: a seed others can read (a careless restore) is refused, not used.
  std::error_code ec;
  const auto perms = fs::status(path, ec).permissions();
  if (ec) {
    return Error("can't check " + path.string() + ": " + ec.message());
  }
  if ((perms & (fs::perms::group_all | fs::perms::others_all)) != fs::perms::none) {
    return Error(path.string() + " is open to others than its owner: chmod 600 it");
  }
#endif
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return Error("can't read " + path.string());
  }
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

} // namespace

Roe<std::string> makeSeedFile(const std::string& file) {
  const fs::path path(file);
  auto exists = present(path);
  if (!exists) {
    return exists.error();
  }
  if (exists.value()) {
    return Error(file + " exists: a seed is never made over another");
  }
  crypto::EnsureSodiumInit();
  crypto::ByteVector bytes(SEED_BYTES);
  randombytes_buf(bytes.data(), bytes.size());
  // Written whole (owner-only, synced) beside it, then linked to its name: a link never replaces a file, so no path,
  // even a wrong "missing" above, overwrites a seed.
  const fs::path staged = fs::path(file + ".new");
  if (auto written = AtomicFileWrite::Write(staged.string(), crypto::BytesToHex(bytes) + "\n"); !written) {
    return Error("can't write " + staged.string() + ": " + written.error().message);
  }
  std::error_code ec;
  fs::create_hard_link(staged, path, ec);
  std::error_code ignored;
  fs::remove(staged, ignored);
  if (ec) {
    return Error("can't make " + file + ": " + ec.message());
  }
  return std::string(bytes.begin(), bytes.end());
}

Roe<crypto::MlDsaKeyPair> keyPairOfSeed(const std::string& seed) {
  crypto::ByteVector bytes(seed.begin(), seed.end());
  auto pair = crypto::MlDsa::GenerateKeyPairFromSeed(bytes);
  crypto::WipeWhole(bytes);
  return pair;
}

DataFolder::~DataFolder() = default;

Roe<std::unique_ptr<DataFolder>> DataFolder::open(const std::string& dir) {
  std::error_code ec;
  fs::create_directories(fs::path(dir) / "keys", ec);
  if (ec) {
    return Error("the data folder " + dir + ": " + ec.message());
  }
  // The folder is the owner's alone: the seeds, and the journal with every account's balance and history (DESIGN
  // § 3.3), its side files and the lock. On Windows this sets no ACL: docs/CONFIGURATION.md says to set the folder's.
  for (const auto& folder : {fs::path(dir), fs::path(dir) / "keys"}) {
    fs::permissions(folder, fs::perms::owner_all, fs::perm_options::replace, ec);
    if (ec) {
      return Error("can't make " + folder.string() + " the owner's alone: " + ec.message());
    }
  }
  auto lock = core::os::OsDirLock::Acquire((fs::path(dir) / "pp-bank.lock").string());
  if (!lock) {
    return Error("the data folder " + dir + " is in use: " + lock.error().message);
  }
  std::unique_ptr<DataFolder> folder(new DataFolder());
  folder->dir_ = dir;
  folder->lock_ = std::move(lock.value());
  auto journalExists = present(folder->journalPath());
  if (!journalExists) {
    return journalExists.error();
  }
  struct SeedFile {
    const char* name;
    std::string* out;
    /**
     * The journal names its key, so once the journal exists the seed is restored, never made again. The ledger key
     * it doesn't name (a bank from before the ledger binding has none, and makes it at its first open since); one lost
     * and made anew owns no series, and the ledger link stops saying so (chain::readSigner).
     */
    bool journalNamesIt;
  };
  for (auto [name, out, journalNamesIt] :
       {SeedFile{"transport", &folder->seeds_.transport, true}, SeedFile{"receipt", &folder->seeds_.receipt, true},
        SeedFile{"account", &folder->seeds_.account, true}, SeedFile{"ledger", &folder->seeds_.ledger, false}}) {
    const fs::path path = fs::path(dir) / "keys" / (std::string(name) + ".seed");
    auto seed = readSeed(path);
    if (!seed) {
      return seed.error();
    }
    if (seed.value()) {
      *out = std::move(*seed.value());
      continue;
    }
    if (journalExists.value() && journalNamesIt) {
      return Error(path.string() + " is missing, and the journal names its key: restore it");
    }
    auto made = makeSeedFile(path.string());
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
  auto pair = keyPairOfSeed(transportSeed);
  if (!pair) {
    return Error("the transport key: " + pair.error().message);
  }
  crypto::WipeWhole(pair->secret_key);
  return amp::PeerIdFromIdentityKey(pair->public_key);
}

Roe<std::unique_ptr<engine::Bank>> openBank(const HostConfig& config, const DataFolder& folder) {
  // The journal first: a failure to open it comes before any key's secret is made.
  auto journal = engine::Journal::open(folder.journalPath());
  if (!journal) {
    return Error("the journal: " + journal.error().message);
  }
  const auto& seeds = folder.seeds();
  auto audience = audienceOf(seeds.transport);
  if (!audience) {
    return audience.error();
  }
  auto receipt = keyPairOfSeed(seeds.receipt);
  if (!receipt) {
    return Error("the receipt key: " + receipt.error().message);
  }
  const auto& s = config.book;
  std::string accountSeed = contract::accountKeySeed(seeds.account, s.series);
  auto account = keyPairOfSeed(accountSeed);
  crypto::WipeWhole(accountSeed);
  if (!account) {
    crypto::WipeWhole(receipt->secret_key);
    return Error("the bank's account key: " + account.error().message);
  }
  // The bank needs the account's public key only.
  crypto::WipeWhole(account->secret_key);

  ledger::program::series::Terms terms;
  terms.startSlot = s.startSlot;
  terms.periodSlots = s.periodSlots;
  terms.deadlineSlots = s.deadlineSlots;
  terms.graceSlots = s.graceSlots;
  terms.kept = static_cast<uint32_t>(s.kept);
  // The bank's own leaf opens in the series' first period, so the book is the same at every start.
  engine::BookConfig book{
      s.series,
      s.vault,
      s.fees,
      s.cap,
      contract::AccountId::ofKey(std::string(account->public_key.begin(), account->public_key.end())),
      contract::accountState(seeds.account, s.series, 0),
      0,
      s.openRefs};
  // Bound to a ledger, a period closes only once its deposits are read (projects/ledger DESIGN § 2).
  book.closesByChain = config.ledger.has_value();
  book.holdMaxMs = s.holdMaxDays * 86'400'000;

  engine::BankConfig bank;
  bank.audience = audience.value();
  bank.receiptPublicKey.assign(receipt->public_key.begin(), receipt->public_key.end());
  bank.receiptSecretKey.assign(receipt->secret_key.begin(), receipt->secret_key.end());
  crypto::WipeWhole(receipt->secret_key);
  bank.network = config.network;
  const auto seconds = [&](uint64_t slots) { return slots * s.clock.slotMs / 1000; };
  bank.periodS = seconds(s.periodSlots);
  bank.deadlineS = seconds(s.deadlineSlots);
  bank.graceS = seconds(s.graceSlots);
  bank.leastDeposit = s.leastDeposit;
  bank.provider = s.provider;

  auto opened = engine::Bank::open(std::move(bank), engine::Book(book, engine::Periods(terms, s.clock)),
                                   std::move(journal.value()));
  if (!opened) {
    return Error(opened.error().message);
  }
  return std::move(opened.value());
}

} // namespace pp::bank::host
