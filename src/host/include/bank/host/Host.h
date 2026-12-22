#ifndef PP_BANK_HOST_HOST_H
#define PP_BANK_HOST_HOST_H

#include "bank/host/HostConfig.h"
#include "bank/host/Teller.h"

#include "common/Error.h"

#include <memory>
#include <string>

namespace pp::bank::host {

class LedgerLink;

/**
 * The binary's pieces started together (projects/host DESIGN § 1), in order: the data folder (its lock first), the
 * bank from its journal, the teller and its ticker, the HTTP binding, the mesh peer with the Amp binding, the ledger
 * link when the settings name a ledger, the status page. A piece that fails stops the ones before it, and the start returns its error. Stopped in reverse.
 */
class Host {
public:
  static Roe<std::unique_ptr<Host>> start(const HostConfig& config);
  /** Stops every piece, the status page first and the data folder's lock last. */
  ~Host();
  Host(const Host&) = delete;
  Host& operator=(const Host&) = delete;

  /** The bank's audience: its mesh peer's PeerId. */
  const std::string& audience() const;
  /** The port the HTTP binding listens on. */
  int httpPort() const;
  /** Where Amp listens (an ADP multiaddr). */
  std::string ampAddress() const;
  /** `host:port` of the status page; empty when it is off. */
  const std::string& statusEndpoint() const;
  Teller& teller();
  /** The link to the chain; nullptr when the bank is unbound. */
  LedgerLink* ledger();

private:
  struct Parts;
  explicit Host(std::unique_ptr<Parts> parts);
  std::unique_ptr<Parts> parts_;
};

} // namespace pp::bank::host

#endif
