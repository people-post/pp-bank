#ifndef PP_BANK_HOST_AMP_BINDING_H
#define PP_BANK_HOST_AMP_BINDING_H

#include "bank/host/Teller.h"

#include "amp/link/AmpGuest.h"
#include "amp/link/RequestServer.h"
#include "common/Error.h"
#include "common/ThreadExecutor.h"

#include <chrono>
#include <cstddef>
#include <memory>
#include <string_view>

namespace pp::bank::host {

/** CALLS § Bindings: the bank's protocol over Amp. */
inline constexpr std::string_view AMP_PROTOCOL = "/pp/rpc/bank/1.0.0";

struct AmpOptions {
  /** A request must come within this long of its channel's open. */
  std::chrono::milliseconds requestDeadline{10'000};
  /** Channels a peer may have waiting at once, and all peers together. */
  size_t maxPerPeer{4};
  size_t maxTotal{256};
  /** The largest answer (a statement's page); a request is at most Amp's control JSON size. */
  size_t maxAnswerBytes{1024 * 1024};
};

/**
 * CALLS' Amp binding: one channel per call, its one message `{ "call", "request" }`, answered with the call's JSON
 * and closed. An envelope that isn't that answers `invalid_request`; a call name the bank doesn't know, `unsupported`
 * (the bank's own answer). Calls run on a thread of the binding's, never on the node's io lane.
 */
class AmpBinding {
public:
  /**
   * Serves on `guest`'s node, whose PeerId must be the teller's audience (CALLS: the PeerId the session authenticated).
   * The teller outlives the binding.
   */
  static Roe<std::unique_ptr<AmpBinding>> serve(Teller& teller, amp::AmpGuest guest, AmpOptions options = {});
  /** Stops: no new channel; the call running finishes, those waiting are dropped and their channels closed. */
  ~AmpBinding();
  AmpBinding(const AmpBinding&) = delete;
  AmpBinding& operator=(const AmpBinding&) = delete;

  /** The answer to one channel's message (the bytes `serve` replies with). */
  static std::string answer(Teller& teller, std::string_view message);

private:
  explicit AmpBinding(amp::AmpGuest guest);

  ThreadExecutor worker_;
  amp::RequestServer server_;
};

} // namespace pp::bank::host

#endif
