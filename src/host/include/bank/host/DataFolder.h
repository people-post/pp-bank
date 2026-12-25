#ifndef PP_BANK_HOST_DATA_FOLDER_H
#define PP_BANK_HOST_DATA_FOLDER_H

#include "bank/engine/Bank.h"
#include "bank/host/HostConfig.h"

#include "common/Error.h"
#include "crypto/MlDsa.h"

#include <memory>
#include <string>

namespace pp::core::os {
class OsDirLock;
}

namespace pp::bank::host {

/** The bank's four seeds, 32 bytes each (projects/host DESIGN § 2, projects/ledger DESIGN § 2). */
struct BankSeeds {
  /** The transport identity: its PeerId is the audience every call is signed for. */
  std::string transport;
  /** The receipt key, fixed for its bond's life. */
  std::string receipt;
  /** The bank's own account: its key and its leaf's chain state (contract accountKeySeed, accountState). */
  std::string account;
  /**
   * The bank's ledger account (its commitments, payouts, answers and rent): it moves no reserves, which are in the
   * vault. The chain names its key (the series' owner), not the journal, so it is made when missing even once the
   * journal exists, and the binding checks it against the series at start.
   */
  std::string ledger;
};

/**
 * The bank's data folder, the owner's alone: `pp-bank.lock` (held while the process runs, so a second one on the same
 * folder exits), `keys/<name>.seed` (hex, owner-only) and `journal.sqlite`. A missing seed is made on first start; once
 * the journal exists a missing seed it names (transport, receipt, account) is refused, never made again, since the
 * journal's receipts and accounts name the old one. A seed others can read is refused (POSIX), and a path the system can't check is an error, never "missing".
 */
class DataFolder {
public:
  static Roe<std::unique_ptr<DataFolder>> open(const std::string& dir);
  ~DataFolder();
  DataFolder(const DataFolder&) = delete;
  DataFolder& operator=(const DataFolder&) = delete;

  const std::string& dir() const { return dir_; }
  std::string journalPath() const;
  const BankSeeds& seeds() const { return seeds_; }

private:
  DataFolder() = default;

  std::string dir_;
  std::unique_ptr<core::os::OsDirLock> lock_;
  BankSeeds seeds_;
};

/**
 * A new random seed in `file` (hex, owner-only), or an error. It never replaces a file: one already there, or one that
 * can't be checked, is an error, and the seed is linked to its name only once written whole.
 */
Roe<std::string> makeSeedFile(const std::string& file);

/**
 * The ML-DSA-65 key pair of a 32-byte seed. The copy of the seed it hands the key generation is wiped; the pair's secret
 * key is the caller's to wipe once it is done with it.
 */
Roe<crypto::MlDsaKeyPair> keyPairOfSeed(const std::string& seed);
/** The transport identity's PeerId from its seed: the bank's audience. */
Roe<std::string> audienceOf(const std::string& transportSeed);

/** The bank the settings and the folder make: its book, its keys, its journal (replayed). */
Roe<std::unique_ptr<engine::Bank>> openBank(const HostConfig& config, const DataFolder& folder);

} // namespace pp::bank::host

#endif
