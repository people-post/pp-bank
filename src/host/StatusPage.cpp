#include "bank/host/StatusPage.h"

#include "core/product/AppVersion.h"
#include "core/product/BuildInfo.h"
#include "core/product/status/ProcessMetrics.h"
#include "core/product/status/StatusHttpServer.h"

namespace pp::bank::host {

struct StatusPage::Server {
  Teller& teller;
  core::StatusHttpServer http;
  ScopedMetricsCollector process;
  ScopedMetricsCollector bank;
  bool started{false};

  explicit Server(Teller& t) : teller(t) {}

  uint64_t journalLast() {
    return teller.withBank([](engine::Bank& bank, int64_t) { return bank.journal().last(); });
  }
};

StatusPage::StatusPage(Teller& teller) : server_(std::make_unique<Server>(teller)) {}

StatusPage::~StatusPage() {
  stop();
}

Roe<std::string> StatusPage::start(const StatusOptions& options) {
  if (server_->started) {
    return Error("the status page is started already");
  }
  core::StatusHttpHost host;
  host.status = [server = server_.get()] {
    common::Object status;
    status.set("service", "pp-bank");
    status.set("version", core::AppVersionString());
    status.set("build", core::BuildIdentity());
    status.set("audience", server->teller.audience());
    status.set("journal_last", server->journalLast());
    return status;
  };
  auto& registry = MetricsRegistry::Global();
  server_->process = core::RegisterProcessMetrics(registry);
  server_->bank = ScopedMetricsCollector(registry, [server = server_.get()](MetricsRegistry& metrics) {
    metrics.Counter("pp_bank_journal_last", "The journal's last position: one per entry written.")
        .Mirror(server->journalLast());
  });
  core::StatusHttpBind bind;
  bind.host = options.host;
  bind.port = options.port;
  core::StatusHttpAuthConfig auth;
  auth.bearer_token = options.token;
  if (auto started = server_->http.Start(bind, std::move(auth), std::move(host)); !started) {
    server_->process = {};
    server_->bank = {};
    return Error("the status page: " + started.error().message);
  }
  server_->started = true;
  return server_->http.BoundEndpoint();
}

void StatusPage::stop() {
  if (!server_->started) {
    return;
  }
  server_->http.Stop();
  server_->bank = {};
  server_->process = {};
  server_->started = false;
}

} // namespace pp::bank::host
