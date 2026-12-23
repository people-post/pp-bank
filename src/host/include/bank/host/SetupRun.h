#ifndef PP_BANK_HOST_SETUP_RUN_H
#define PP_BANK_HOST_SETUP_RUN_H

#include "bank/host/HostConfig.h"

#include "bank/chain/ChainView.h"
#include "bank/chain/Setup.h"

#include "bank/engine/Bank.h"

#include "common/Error.h"

#include <functional>
#include <optional>
#include <string>

namespace pp::bank::host {

/** The setup's terms from the settings and the bank's receipt key (projects/ledger DESIGN § 2, "Setup, step by step"). */
chain::SetupTerms setupTermsOf(const HostConfig& config, const std::string& receiptPublicKey);

/** How a setup run ended. */
enum class SetupEnd : uint8_t {
  /** The series, the vault and the bond made, each in a final block. */
  Done = 1,
  /** It can't go on until the operator changes something: what it said last is why. */
  Stopped = 2,
  /** Asked to stop: a later run picks up where it ended. */
  Interrupted = 3,
};

/**
 * Steps `setup` over `chain` for `bank` until it is done, stops or `interrupted()`: each step plans from the book,
 * reads, journals what it found (its settlements once final), sends the setup's records, and says each new thing it
 * did or waits for through `say`; a read that fails is said and tried again. `pause()` waits between steps.
 */
SetupEnd stepSetup(chain::Setup& setup, chain::ChainView& chain, engine::Bank& bank,
                   const std::function<int64_t()>& nowS, const std::function<bool()>& interrupted,
                   const std::function<void()>& pause, const std::function<void(const std::string&)>& say);

/**
 * `pp-bank setup`: the data folder held, the bank opened from its journal, the mesh started serving no calls, and
 * pp-ledger's client to the operator's relay; then `stepSetup`, a step every `ledger.step_ms`.
 */
Roe<SetupEnd> runSetup(const HostConfig& config, const std::function<bool()>& interrupted,
                       const std::function<void(const std::string&)>& say);

/**
 * `pp-bank setup close [<period>]` (projects/ledger DESIGN § 2, "Closing, step by step"), with the bank stopped: the
 * data folder held, the bank opened from its journal, its closing journaled with period `last` (by default the
 * book's open one, the first the chain hasn't closed). Said again with the same period it changes nothing; the steps after it are the ledger link's.
 */
Roe<std::string> closeBank(const HostConfig& config, std::optional<uint64_t> last, int64_t nowMs);

} // namespace pp::bank::host

#endif
