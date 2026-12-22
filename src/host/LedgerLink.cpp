#include "bank/host/LedgerLink.h"

#include "bank/host/BankNode.h"

#include "bank/chain/ClientChainView.h"

#include "common/Logger.h"
#include "common/ThreadExecutor.h"
#include "ledger/client/Client.h"
#include "ledger/network/HostedAmpRuntime.h"

#include <optional>

namespace pp::bank::host {

namespace {

constexpr const char* RELAY_KEY = "relay";
// The operator's own relay is near: a read that takes longer is a failure, tried again at the next step. A stop waits
// at most this long (twice it for a block or an account) for a read in flight.
constexpr std::chrono::milliseconds READ_TIMEOUT{5000};

logging::Logger ledgerLog() {
  return logging::getLogger("bank.ledger");
}

} // namespace

/** pp-ledger's client on the node's Amp; the hosted runtime closes before the node stops. */
struct LedgerLink::Client {
  std::unique_ptr<ledger::network::HostedAmpRuntime> amp;
  std::unique_ptr<ledger::Client> client;
  std::unique_ptr<chain::ClientChainView> view;

  ~Client() {
    view.reset();
    client.reset();
    if (amp) {
      amp->closeHosted();
    }
  }
};

/** Steps every `every` on a thread of its own until it stops or the link goes. */
struct LedgerLink::Stepper {
  LedgerLink& link;
  std::chrono::milliseconds every;
  ThreadExecutor executor;

  Stepper(LedgerLink& l, std::chrono::milliseconds e) : link(l), every(e) { next(); }
  ~Stepper() { executor.Stop(); }

  void next() {
    executor.PostAfter(every, [this] {
      if (link.step().stop.empty()) {
        next();
      }
    });
  }
};

Roe<std::unique_ptr<LedgerLink>> LedgerLink::start(Teller& teller, BankNode& node, const LedgerSettings& settings) {
  auto genesis = genesisHashBytes(settings.genesisHash);
  if (!genesis) {
    return genesis.error();
  }
  auto guest = node.ampGuest();
  if (!guest) {
    return Error("the ledger link: the bank's node has no Amp");
  }
  auto parts = std::make_unique<Client>();
  parts->amp = std::make_unique<ledger::network::HostedAmpRuntime>(
      ledger::network::HostedAmpRuntime::Host{*guest, [&node] { return node.listenAddress(); }});
  parts->client = std::make_unique<ledger::Client>();
  parts->client->setRequestTimeout(READ_TIMEOUT);
  parts->client->attachAmpTransport(*parts->amp, RELAY_KEY);
  if (auto peer = parts->client->setAmpPeer(RELAY_KEY, settings.relay); !peer) {
    return Error("the ledger link: the relay " + settings.relay + ": " + peer.error().message);
  }
  parts->view = std::make_unique<chain::ClientChainView>(*parts->client, genesis.value());
  auto link = std::make_unique<LedgerLink>(teller, *parts->view, settings.relay);
  link->client_ = std::move(parts);
  link->stepper_ = std::make_unique<Stepper>(*link, settings.step);
  return link;
}

LedgerLink::LedgerLink(Teller& teller, chain::ChainView& chain, std::string relay)
    : teller_(teller),
      binding_(std::make_unique<chain::Binding>(
          chain, teller.withBank([](engine::Bank& bank, int64_t) { return bank.book().config().vault; }))) {
  state_.relay = std::move(relay);
}

LedgerLink::~LedgerLink() {
  // The stepper first, so no step runs on the binding or the client as they go.
  stepper_.reset();
  binding_.reset();
  client_.reset();
}

LedgerState LedgerLink::step() {
  if (!state().stop.empty()) {
    return state();
  }
  const auto ask =
      teller_.withBank([](engine::Bank& bank, int64_t nowMs) { return chain::Binding::plan(bank.book(), nowMs); });
  auto read = binding_->read(ask);
  std::optional<chain::BindingTick> tick;
  std::string failed;
  if (!read) {
    failed = read.error().message;
  } else {
    auto applied = teller_.withBank(
        [&](engine::Bank& bank, int64_t nowMs) { return chain::Binding::apply(bank, ask, read.value(), nowMs); });
    if (applied) {
      tick = std::move(applied.value());
    } else {
      failed = applied.error().message;
    }
  }
  std::lock_guard lock(mutex_);
  if (!tick) {
    ++state_.readErrors;
    state_.lastError = failed;
    ledgerLog().warning << "the ledger: " << failed;
    return state_;
  }
  state_.pending = tick->pending.size();
  if (!tick->stop.empty()) {
    state_.stop = tick->stop;
    ledgerLog().error << "the ledger link stops until a restart: " << state_.stop;
    return state_;
  }
  if (tick->deposits > 0 || tick->closed) {
    ledgerLog().info << "the ledger: " << tick->deposits << " deposits accounted for"
                     << (tick->closed ? ", period " + std::to_string(*tick->closed) + " closed" : "");
  }
  return state_;
}

LedgerState LedgerLink::state() const {
  std::lock_guard lock(mutex_);
  return state_;
}

} // namespace pp::bank::host
