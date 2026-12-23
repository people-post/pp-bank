#ifndef PP_BANK_HOST_LEDGER_CLIENT_H
#define PP_BANK_HOST_LEDGER_CLIENT_H

#include "bank/host/HostConfig.h"

#include "bank/chain/ChainView.h"

#include "common/Error.h"

#include <memory>
#include <string>

namespace pp::bank::host {

class BankNode;

/** The bank's ledger key (projects/ledger DESIGN § 2, "The ledger key"), and the chain it signs for. */
struct LedgerKey {
  /** Raw ML-DSA-65. */
  std::string publicKey;
  std::string secretKey;
  /** Raw 32 bytes: block 0's hash, which every record names. */
  std::string genesisHash;
};

/** The ledger key from its seed, for the chain `settings` pin. */
Roe<LedgerKey> ledgerKeyOf(const LedgerSettings& settings, const std::string& ledgerSeed);

/**
 * pp-ledger's client on the bank's node (projects/host DESIGN § 1): its one peer the operator's relay, reached by its
 * PeerId over the node's Amp, behind the checks of `ClientChainView`. The ledger link and the setup read through it.
 */
class LedgerClient {
public:
  static Roe<std::unique_ptr<LedgerClient>> open(BankNode& node, const LedgerSettings& settings,
                                                 const std::string& genesisHash);
  /** The hosted runtime closes after the client and the view. */
  ~LedgerClient();
  LedgerClient(const LedgerClient&) = delete;
  LedgerClient& operator=(const LedgerClient&) = delete;

  chain::ChainView& view();

private:
  LedgerClient();
  struct Parts;
  std::unique_ptr<Parts> parts_;
};

} // namespace pp::bank::host

#endif
