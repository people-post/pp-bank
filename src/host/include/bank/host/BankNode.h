#ifndef PP_BANK_HOST_BANK_NODE_H
#define PP_BANK_HOST_BANK_NODE_H

#include "bank/host/AmpBinding.h"
#include "bank/host/Teller.h"

#include "common/Error.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pp::mesh {
class MeshHost;
}

namespace pp::bank::host {

struct MeshOptions {
  /** The bank's UDP port for Amp; 0: any free one. */
  uint16_t udpPort{0};
  /** Peers it dials first (ADP multiaddrs). */
  std::vector<std::string> bootstrapPeers;
  /** The public addresses it advertises (a node behind a fixed public address). */
  std::vector<std::string> advertiseMultiaddrs;
  /** Map the Amp port on the router when its own address isn't reached (PCP, NAT-PMP, UPnP-IGD). */
  bool routerMapping{false};
  /** Probe its reachability after the start, and again on the mesh's schedule. */
  bool reachabilityProbe{true};
};

/**
 * The bank's mesh peer (pp-specs programs/bank BA014): pp-cpp-mesh's host as a serving node that serves no mesh service
 * (no circuit or media relay, no DHT), a punch target only (`punch_introducer` off), so it carries no one else's
 * traffic. Its identity is the transport seed's, so its PeerId is the bank's audience; CALLS' Amp binding serves on it,
 * and the mesh's operator metrics join the process's registry, the bank's protocol counted by name.
 */
class BankNode {
public:
  BankNode();
  /** Stops. */
  ~BankNode();
  BankNode(const BankNode&) = delete;
  BankNode& operator=(const BankNode&) = delete;

  /** Starts the mesh with the transport seed's key and serves `teller` on it. Once. */
  Roe<void> start(const MeshOptions& options, const std::string& transportSeed, Teller& teller, AmpOptions amp = {});
  /** Starts the mesh alone, serving no calls: a client's Amp (the setup's). Once. */
  Roe<void> startMesh(const MeshOptions& options, const std::string& transportSeed);
  /** Stops the binding, then the mesh. Idempotent. */
  void stop();

  /** The node's PeerId (the bank's audience); empty before the start. */
  std::string peerId() const;
  /** Where Amp listens (an ADP multiaddr); empty before the start. */
  std::string listenAddress() const;
  /** The node's Amp, for a client on it (the ledger link); nothing before the start. */
  std::optional<amp::AmpGuest> ampGuest();

private:
  struct Parts;
  std::unique_ptr<Parts> parts_;
};

} // namespace pp::bank::host

#endif
