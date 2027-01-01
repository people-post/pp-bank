#ifndef PP_BANK_HOST_HOST_CONFIG_H
#define PP_BANK_HOST_HOST_CONFIG_H

#include "bank/contract/Calls.h"
#include "bank/engine/Periods.h"
#include "bank/host/BankNode.h"
#include "bank/host/HttpBinding.h"
#include "bank/host/StatusPage.h"

#include "common/Error.h"

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>

/**
 * The binary's settings (projects/host DESIGN § 3): one JSON file, then the environment over it, as pp-node's operator
 * shape has them. A key the file doesn't know is refused, so a misspelt one never runs as a default.
 */
namespace pp::bank::host {

/** What the bank keeps to: its series and vault on the ledger, its limits (`describe` states them). */
struct BookSettings {
  uint64_t series{0};
  uint64_t vault{0};
  /** The bond answering for the series: the setup makes it at this id; 0 before a setup. */
  uint64_t bond{0};
  /** No account loads past it (BA019: deposits only). */
  uint64_t cap{0};
  uint64_t leastDeposit{0};
  /** Deposit references an account may hold open (CALLS `deposit_ref`); above 0. */
  uint64_t openRefs{4};
  /** The longest a hold lives, in days: 1 to 365 (`describe` states it in slots). */
  uint64_t holdMaxDays{30};
  std::map<contract::CallName, uint64_t> fees;
  /** The series' periods, in the network's slots, and the slots in time. Phase 3 reads them from the ledger. */
  uint64_t startSlot{0};
  uint64_t periodSlots{0};
  uint64_t deadlineSlots{0};
  uint64_t graceSlots{0};
  /** How many commitments the series keeps (FORMATS § 10: 30): an emptied leaf stays in the trees that long. */
  uint64_t kept{30};
  engine::SlotClock clock;
  /** The bank's provider, or empty. */
  std::string provider;
};

/** The chain the bank is bound to (projects/ledger DESIGN § 2: its own relay, pinned). */
struct LedgerSettings {
  /** The operator's own relay: its Amp multiaddr, ending in `/p2p/<PeerId>`. */
  std::string relay;
  /** The network's genesis hash as the operator pinned it: 64 hex digits. */
  std::string genesisHash;
  /** How often the link reads the chain. */
  std::chrono::milliseconds step{2000};
  /** The bank's ledger account, keyed by its ledger key alone: the setup makes the series' accounts from it. */
  uint64_t account{0};
  /** How far ahead of what its series needs each of the bank's program accounts has its rent paid. */
  uint64_t rentWeeks{4};
};

/**
 * What the setup makes the series, the vault and the bond with beside the book's terms (projects/ledger DESIGN § 2,
 * "Setup, step by step"): fixed once they are made. A 0 (none for the prover's share) takes the network's bound.
 */
struct SetupSettings {
  /** What the bond holds at stake: above 0. */
  uint64_t stake{0};
  /** The bond's check window and release delay, in slots: 0, the network's least. */
  uint64_t checkWindowSlots{0};
  uint64_t releaseDelaySlots{0};
  /** The prover's share of a slash, in parts in 10 000: none, the network's most. */
  std::optional<uint32_t> proverShare;
  /** The renewal periods of rent each distribution of a slash gets: 0, the network's least. */
  uint32_t rentPeriods{0};
  /** What a day late costs, in parts in 10 000 of the stake: 0, the network's least. */
  uint32_t lateFee{0};
  /** The vault's rings: how many deposit records and payouts it keeps. */
  uint32_t depositsKept{4096};
  uint32_t payoutsKept{4096};
};

struct HostConfig {
  /** The data folder: the lock, the keys, the journal. Required. */
  std::string dataDir;
  std::string network{"testnet"};
  HttpOptions http;
  /** The operator's status page; nothing: off. */
  std::optional<StatusOptions> status{StatusOptions{}};
  /** The bank's mesh peer, where CALLS' Amp binding serves. */
  MeshOptions mesh;
  /** How often the ticker runs. */
  std::chrono::milliseconds tick{1000};
  BookSettings book;
  /** The chain; nothing: unbound, as in phase 2 (tests and conformance runs, no deposits). */
  std::optional<LedgerSettings> ledger;
  /** Read by `pp-bank setup` alone. */
  SetupSettings setup;
};

/** The settings from a file's text, its keys checked; the environment not read. */
Roe<HostConfig> parseHostConfig(const std::string& json);

/**
 * The environment over `config`: PP_BANK_DATA_DIR, PP_BANK_NETWORK, PP_BANK_HTTP_HOST, PP_BANK_HTTP_PORT,
 * PP_BANK_HTTP_TLS_CERT, PP_BANK_HTTP_TLS_KEY, PP_BANK_STATUS (`host:port`, a bare port for loopback, `off`),
 * PP_BANK_STATUS_TOKEN, PP_BANK_MESH_UDP_PORT, PP_BANK_LEDGER_RELAY and PP_BANK_LEDGER_GENESIS_HASH (either one binds
 * the bank to a ledger). A bad value is refused.
 */
Roe<void> applyHostEnvironment(HostConfig& config);

/**
 * Whether the settings make a bank: a data folder, a network, a series and a vault, periods and slots above 0, TLS
 * files both or neither, a token on a status page off loopback, and a ledger's relay with its PeerId and a genesis hash
 * of 32 bytes.
 */
Roe<void> checkHostConfig(const HostConfig& config);

/** Whether the settings make the setup's accounts as well: a ledger, its account, the bond's id, a stake, the rings. */
Roe<void> checkSetupConfig(const HostConfig& config);

/** `ledger.genesis_hash` as raw bytes (32). */
Roe<std::string> genesisHashBytes(const std::string& hex);

/** The file at `path` (none: the defaults), the environment over it, checked. */
Roe<HostConfig> loadHostConfig(const std::string& path);

/** The file the binary reads: `--config <path>`, else PP_BANK_CONFIG; empty when neither names one. */
std::string hostConfigPath(int argc, const char* const* argv);

} // namespace pp::bank::host

#endif
