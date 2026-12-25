#include "bank/host/BankNode.h"

#include "common/ThreadExecutor.h"
#include "common/metrics/MetricsRegistry.h"
#include "crypto/MlDsa.h"
#include "crypto/Secret.h"
#include "mesh/host/MeshHost.h"

namespace pp::bank::host {

struct BankNode::Parts {
  std::shared_ptr<ThreadExecutor> work;
  std::shared_ptr<ThreadExecutor> blocking;
  std::unique_ptr<mesh::MeshHost> mesh;
  std::unique_ptr<AmpBinding> binding;
};

BankNode::BankNode() : parts_(std::make_unique<Parts>()) {}

BankNode::~BankNode() {
  stop();
}

Roe<void> BankNode::start(const MeshOptions& options, const std::string& transportSeed, Teller& teller,
                          AmpOptions amp) {
  if (auto started = startMesh(options, transportSeed); !started) {
    return started;
  }
  auto binding = AmpBinding::serve(teller, *parts_->mesh->AmpGuest(), amp);
  if (!binding) {
    stop();
    return binding.error();
  }
  parts_->binding = std::move(binding.value());
  return {};
}

Roe<void> BankNode::startMesh(const MeshOptions& options, const std::string& transportSeed) {
  if (parts_->mesh) {
    return Error("the bank's node is started already");
  }
  auto pair = crypto::MlDsa::GenerateKeyPairFromSeed(crypto::ByteVector(transportSeed.begin(), transportSeed.end()));
  if (!pair) {
    return Error("the transport key: " + pair.error().message);
  }
  // The signer holds the secret key in one place, wiped when the last copy goes; the pair's copy is wiped here.
  auto identity =
      mesh::MeshIdentityConfig::FromSecretKey(crypto::SecretBytes::Take(std::move(pair->secret_key)), pair->public_key);
  if (!identity) {
    return Error("the transport key: " + identity.error().message);
  }
  mesh::MeshHostConfig config;
  config.host = std::move(identity.value());
  // Others connect to it: a server's link table and budgets. It serves them no mesh service, and introduces no one in
  // a hole punch: a punch target only.
  config.role = mesh::MeshRole::ServingNode;
  config.services = {};
  config.punch_introducer = false;
  config.mesh_enabled = true;
  config.amp_udp_port = options.udpPort;
  config.bootstrap_peers = options.bootstrapPeers;
  config.advertise_multiaddrs = options.advertiseMultiaddrs;
  config.router_mapping = options.routerMapping;
  config.start_reachability_probe = options.reachabilityProbe;

  parts_->work = std::make_shared<ThreadExecutor>();
  parts_->blocking = std::make_shared<ThreadExecutor>();
  auto host =
      std::make_unique<mesh::MeshHost>(mesh::MeshExecutors{parts_->work, parts_->blocking}, MetricsRegistry::Global());
  host->CollectOperatorMetrics({{AMP_PROTOCOL.data(), "bank"}});
  if (auto started = host->Start(config); !started) {
    return Error("the mesh: " + started.error().message);
  }
  if (!host->AmpGuest()) {
    host->Stop();
    return Error("the mesh started without Amp");
  }
  parts_->mesh = std::move(host);
  return {};
}

void BankNode::stop() {
  // The binding's ports are good until the mesh stops: the binding goes first.
  parts_->binding.reset();
  if (parts_->mesh) {
    parts_->mesh->Stop();
    parts_->mesh.reset();
  }
  if (parts_->work) {
    parts_->work->Stop();
    parts_->blocking->Stop();
    parts_->work.reset();
    parts_->blocking.reset();
  }
}

std::string BankNode::peerId() const {
  return parts_->mesh ? parts_->mesh->LocalPeerId() : std::string();
}

std::optional<amp::AmpGuest> BankNode::ampGuest() {
  return parts_->mesh ? parts_->mesh->AmpGuest() : std::nullopt;
}

std::string BankNode::listenAddress() const {
  return parts_->mesh ? parts_->mesh->AmpListenMultiaddr() : std::string();
}

} // namespace pp::bank::host
