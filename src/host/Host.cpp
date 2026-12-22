#include "bank/host/Host.h"

#include "bank/host/BankNode.h"
#include "bank/host/DataFolder.h"
#include "bank/host/HttpBinding.h"
#include "bank/host/LedgerLink.h"
#include "bank/host/StatusPage.h"
#include "bank/host/Ticker.h"

#include "common/Logger.h"
#include "core/product/status/StatusHttpProtocol.h"

namespace pp::bank::host {

// Members are destroyed in reverse: the status page, the ledger link, the node, HTTP, the ticker, the teller, then the folder's lock.
struct Host::Parts {
  std::unique_ptr<DataFolder> folder;
  std::unique_ptr<Teller> teller;
  std::unique_ptr<Ticker> ticker;
  std::unique_ptr<HttpBinding> http;
  int httpPort{0};
  std::unique_ptr<BankNode> node;
  std::unique_ptr<LedgerLink> link;
  std::unique_ptr<StatusPage> status;
  std::string statusEndpoint;
};

Host::Host(std::unique_ptr<Parts> parts) : parts_(std::move(parts)) {}

Host::~Host() = default;

Roe<std::unique_ptr<Host>> Host::start(const HostConfig& config) {
  auto parts = std::make_unique<Parts>();
  auto folder = DataFolder::open(config.dataDir);
  if (!folder) {
    return folder.error();
  }
  parts->folder = std::move(folder.value());
  auto bank = openBank(config, *parts->folder);
  if (!bank) {
    return bank.error();
  }
  parts->teller = std::make_unique<Teller>(std::move(bank.value()), systemNowMs);
  parts->ticker = std::make_unique<Ticker>(*parts->teller, config.tick);

  parts->http = std::make_unique<HttpBinding>(*parts->teller, config.http);
  auto port = parts->http->start();
  if (!port) {
    return Error("the HTTP binding: " + port.error().message);
  }
  parts->httpPort = port.value();
  if (config.http.tlsCertFile.empty() && !core::IsLoopbackStatusBindHost(config.http.host)) {
    // Answers carry balances: off loopback, plain HTTP is right only behind a front that terminates TLS.
    logging::getLogger("pp-bank").warning << "the calls are plain HTTP on " << config.http.host
                                          << ": put a TLS front before it, or set http.tls_cert and http.tls_key";
  }

  parts->node = std::make_unique<BankNode>();
  if (auto started = parts->node->start(config.mesh, parts->folder->seeds().transport, *parts->teller); !started) {
    return started.error();
  }

  if (config.ledger) {
    auto link = LedgerLink::start(*parts->teller, *parts->node, *config.ledger, parts->folder->seeds().ledger);
    if (!link) {
      return link.error();
    }
    parts->link = std::move(link.value());
  }

  if (config.status) {
    parts->status = std::make_unique<StatusPage>(*parts->teller, parts->link.get());
    auto endpoint = parts->status->start(*config.status);
    if (!endpoint) {
      return endpoint.error();
    }
    parts->statusEndpoint = endpoint.value();
  }
  return std::unique_ptr<Host>(new Host(std::move(parts)));
}

const std::string& Host::audience() const {
  return parts_->teller->audience();
}

int Host::httpPort() const {
  return parts_->httpPort;
}

std::string Host::ampAddress() const {
  return parts_->node->listenAddress();
}

const std::string& Host::statusEndpoint() const {
  return parts_->statusEndpoint;
}

LedgerLink* Host::ledger() {
  return parts_->link.get();
}

Teller& Host::teller() {
  return *parts_->teller;
}

} // namespace pp::bank::host
