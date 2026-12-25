#include "bank/host/LedgerClient.h"

#include "bank/host/BankNode.h"
#include "bank/host/DataFolder.h"

#include "bank/chain/ClientChainView.h"

#include "crypto/MlDsa.h"
#include "crypto/Secret.h"
#include "ledger/client/Client.h"
#include "ledger/network/HostedAmpRuntime.h"

#include <chrono>

namespace pp::bank::host {

namespace {

constexpr const char* RELAY_KEY = "relay";
// The operator's own relay is near: a read that takes longer is a failure, tried again at the next step. A stop waits
// at most this long (twice it for a block or an account) for a read in flight.
constexpr std::chrono::milliseconds READ_TIMEOUT{5000};

} // namespace

struct LedgerClient::Parts {
  std::unique_ptr<ledger::network::HostedAmpRuntime> amp;
  std::unique_ptr<ledger::Client> client;
  std::unique_ptr<chain::ClientChainView> view;
};

Roe<LedgerKey> ledgerKeyOf(const LedgerSettings& settings, const std::string& ledgerSeed) {
  auto genesis = genesisHashBytes(settings.genesisHash);
  if (!genesis) {
    return genesis.error();
  }
  auto pair = keyPairOfSeed(ledgerSeed);
  if (!pair) {
    return Error("the ledger key: " + pair.error().message);
  }
  LedgerKey key{std::string(pair->public_key.begin(), pair->public_key.end()),
                std::string(pair->secret_key.begin(), pair->secret_key.end()), genesis.value()};
  crypto::WipeWhole(pair->secret_key);
  return key;
}

LedgerClient::LedgerClient() : parts_(std::make_unique<Parts>()) {}

LedgerClient::~LedgerClient() {
  parts_->view.reset();
  parts_->client.reset();
  if (parts_->amp) {
    parts_->amp->closeHosted();
  }
}

Roe<std::unique_ptr<LedgerClient>> LedgerClient::open(BankNode& node, const LedgerSettings& settings,
                                                      const std::string& genesisHash) {
  auto guest = node.ampGuest();
  if (!guest) {
    return Error("the ledger link: the bank's node has no Amp");
  }
  std::unique_ptr<LedgerClient> out(new LedgerClient());
  Parts& parts = *out->parts_;
  parts.amp = std::make_unique<ledger::network::HostedAmpRuntime>(
      ledger::network::HostedAmpRuntime::Host{*guest, [&node] { return node.listenAddress(); }});
  parts.client = std::make_unique<ledger::Client>();
  parts.client->setRequestTimeout(READ_TIMEOUT);
  parts.client->attachAmpTransport(*parts.amp, RELAY_KEY);
  if (auto peer = parts.client->setAmpPeer(RELAY_KEY, settings.relay); !peer) {
    return Error("the ledger link: the relay " + settings.relay + ": " + peer.error().message);
  }
  parts.view = std::make_unique<chain::ClientChainView>(*parts.client, genesisHash);
  return out;
}

chain::ChainView& LedgerClient::view() {
  return *parts_->view;
}

} // namespace pp::bank::host
