#ifndef PP_BANK_HOST_LEDGER_LINK_H
#define PP_BANK_HOST_LEDGER_LINK_H

#include "bank/host/HostConfig.h"
#include "bank/host/Teller.h"

#include "bank/chain/Binding.h"

#include "common/Error.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

namespace pp::bank::host {

class BankNode;

/** What the link last saw: for `/status` and `/metrics`. */
struct LedgerState {
  /** The relay it reads from. */
  std::string relay;
  /** Why it stopped, for the operator; empty while it runs. A stop holds until a restart. */
  std::string stop;
  /** Deposits in the vault not final yet, at the last read. */
  size_t pending{0};
  /** Reads that failed (the relay unreached, a reply refused), each tried again at the next step. */
  uint64_t readErrors{0};
  std::string lastError;
};

/**
 * Phase 3's link to the chain (projects/host DESIGN § 1, § 2): pp-ledger's client on the bank's mesh peer, its one
 * peer the operator's relay, under the checks of `ClientChainView`; and the deposits' `Binding`, stepped on a thread
 * of its own. Each step plans from the book and applies to it through the teller, and reads the chain between,
 * holding nothing, so a call never waits on the relay.
 */
class LedgerLink {
public:
  /** The client on `node`'s Amp, its peer `settings.relay`, block 0 checked against the pinned hash; steps. */
  static Roe<std::unique_ptr<LedgerLink>> start(Teller& teller, BankNode& node, const LedgerSettings& settings);
  /** Over `chain`, stepped by `step()` alone: tests. */
  LedgerLink(Teller& teller, chain::ChainView& chain, std::string relay = {});
  /** Stops: no step after it returns. */
  ~LedgerLink();
  LedgerLink(const LedgerLink&) = delete;
  LedgerLink& operator=(const LedgerLink&) = delete;

  /** One step: plan, read, apply. Nothing once stopped. */
  LedgerState step();
  LedgerState state() const;

private:
  struct Client;
  struct Stepper;

  Teller& teller_;
  /** The client parts when it made them (start); nothing over a chain handed in. */
  std::unique_ptr<Client> client_;
  std::unique_ptr<chain::Binding> binding_;
  mutable std::mutex mutex_;
  LedgerState state_;
  /** Last, so it stops first. */
  std::unique_ptr<Stepper> stepper_;
};

} // namespace pp::bank::host

#endif
