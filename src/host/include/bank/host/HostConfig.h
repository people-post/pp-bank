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
  /** No account loads past it (BA019: deposits only). */
  uint64_t cap{0};
  uint64_t leastDeposit{0};
  /** Deposit references an account may hold open (CALLS `deposit_ref`); above 0. */
  uint64_t openRefs{4};
  std::map<contract::CallName, uint64_t> fees;
  /** The series' periods, in the network's slots, and the slots in time. Phase 3 reads them from the ledger. */
  uint64_t startSlot{0};
  uint64_t periodSlots{0};
  uint64_t deadlineSlots{0};
  uint64_t graceSlots{0};
  engine::SlotClock clock;
  /** The bank's provider, or empty. */
  std::string provider;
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
};

/** The settings from a file's text, its keys checked; the environment not read. */
Roe<HostConfig> parseHostConfig(const std::string& json);

/**
 * The environment over `config`: PP_BANK_DATA_DIR, PP_BANK_NETWORK, PP_BANK_HTTP_HOST, PP_BANK_HTTP_PORT,
 * PP_BANK_HTTP_TLS_CERT, PP_BANK_HTTP_TLS_KEY,
 * PP_BANK_STATUS (`host:port`, a bare port for loopback, `off`), PP_BANK_STATUS_TOKEN, PP_BANK_MESH_UDP_PORT. A bad value
 * is refused.
 */
Roe<void> applyHostEnvironment(HostConfig& config);

/**
 * Whether the settings make a bank: a data folder, a network, a series and a vault, periods and slots above 0, TLS
 * files both or neither, and a token on a status page off loopback.
 */
Roe<void> checkHostConfig(const HostConfig& config);

/** The file at `path` (none: the defaults), the environment over it, checked. */
Roe<HostConfig> loadHostConfig(const std::string& path);

/** The file the binary reads: `--config <path>`, else PP_BANK_CONFIG; empty when neither names one. */
std::string hostConfigPath(int argc, const char* const* argv);

} // namespace pp::bank::host

#endif
