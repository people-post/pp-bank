#ifndef PP_BANK_HOST_STATUS_PAGE_H
#define PP_BANK_HOST_STATUS_PAGE_H

#include "bank/host/Teller.h"

#include "common/Error.h"

#include <cstdint>
#include <memory>
#include <string>

namespace pp::bank::host {

class LedgerLink;

struct StatusOptions {
  /** The address to listen on (numeric, loopback unless an operator exposes it), and the port; 0: any free port. */
  std::string host{"127.0.0.1"};
  uint16_t port{0};
  /** A bearer token every request must carry; empty: none. */
  std::string token;
};

/**
 * The operator's page (projects/host DESIGN): pp-cpp-core's status server with `/healthz`, `/status` (the build, the
 * audience, the journal's last position, the ledger link's state) and `/metrics` (the process's metrics and the
 * bank's). For operators, not account holders: it answers nothing a call would.
 */
class StatusPage {
public:
  /** `ledger` (may be nullptr: unbound) must outlive the page. */
  StatusPage(Teller& teller, const LedgerLink* ledger = nullptr);
  /** Stops. */
  ~StatusPage();
  StatusPage(const StatusPage&) = delete;
  StatusPage& operator=(const StatusPage&) = delete;

  /** Binds and serves on a thread of its own; `host:port` as bound. Once. */
  Roe<std::string> start(const StatusOptions& options);
  /** Stops serving; no handler runs after it returns. Idempotent. */
  void stop();

private:
  struct Server;
  std::unique_ptr<Server> server_;
};

} // namespace pp::bank::host

#endif
