#include "bank/host/StatusPage.h"

#include "bank/host/LedgerLink.h"

#include "common/LogText.h"
#include "core/product/AppVersion.h"
#include "core/product/BuildInfo.h"
#include "core/product/status/ProcessMetrics.h"
#include "core/product/status/StatusHttpServer.h"

#include <memory>

namespace pp::bank::host {

namespace {

/** The most of a text that may carry a node's words /status shows: the bank's own words around a node's reason. */
constexpr size_t STATUS_TEXT_BYTES = 1024;

} // namespace

/** The book's side of the ledger link: where its deposits and periods are. */
struct BookPlace {
  uint64_t depositsFrom{0};
  uint64_t openPeriod{0};
  bool overdue{false};
};

struct StatusPage::Server {
  Teller& teller;
  const LedgerLink* ledger;
  core::StatusHttpServer http;
  ScopedMetricsCollector process;
  ScopedMetricsCollector collector;
  bool started{false};

  Server(Teller& t, const LedgerLink* l) : teller(t), ledger(l) {}

  BookPlace bookPlace() {
    return teller.withBank([](engine::Bank& bank, int64_t nowMs) {
      const auto& book = bank.book();
      return BookPlace{book.depositsFrom(), book.firstOpen(), book.overdue(nowMs)};
    });
  }

  /**
   * Text built from what the chain or a node holds (a stop, a refusal, a read's error, a wait, an alarm): one line of
   * valid UTF-8, never longer than STATUS_TEXT_BYTES.
   */
  static std::string outside(const std::string& text) { return logging::LogOutsideText(text, STATUS_TEXT_BYTES); }

  common::Object ledgerStatus() {
    const LedgerState state = ledger->state();
    const BookPlace place = bookPlace();
    common::Object out;
    out.set("relay", state.relay);
    out.set("stop", outside(state.stop));
    common::Object stopped;
    for (const auto& [piece, why] : state.stopped) {
      stopped.set(piece, outside(why));
    }
    out.set("stopped", std::move(stopped));
    std::vector<common::Value> disputes;
    for (const std::string& dispute : state.disputes) {
      disputes.emplace_back(outside(dispute));
    }
    out.set("disputes", common::Object::array(std::move(disputes)));
    out.set("pending", static_cast<uint64_t>(state.pending));
    out.set("read_errors", state.readErrors);
    out.set("last_error", outside(state.lastError));
    out.set("ledger_account", state.ledgerAccount);
    out.set("waits", outside(state.waits));
    out.set("closed", state.closed);
    out.set("records_pending", static_cast<uint64_t>(state.recordsPending));
    out.set("refused", state.refused);
    out.set("last_refusal", outside(state.lastRefusal));
    out.set("finalized", state.finalized);
    out.set("relay_finalized", state.relayFinalized);
    out.set("followed", state.followed);
    out.set("challenges_open", static_cast<uint64_t>(state.challengesOpen));
    std::vector<common::Value> alarms;
    for (const std::string& alarm : state.challengeAlarms) {
      alarms.emplace_back(outside(alarm));
    }
    out.set("challenge_alarms", common::Object::array(std::move(alarms)));
    std::vector<common::Value> rent;
    for (const chain::RentStanding& standing : state.rent) {
      common::Object one;
      one.set("account", standing.account);
      one.set("what", standing.what);
      one.set("paid_through", standing.paidThrough);
      one.set("needs", standing.needs);
      rent.emplace_back(std::make_shared<common::Object>(std::move(one)));
    }
    out.set("rent", common::Object::array(std::move(rent)));
    out.set("ledger_balance", state.ledgerBalance);
    std::vector<common::Value> rentAlarms;
    for (const std::string& alarm : state.rentAlarms) {
      rentAlarms.emplace_back(outside(alarm));
    }
    out.set("rent_alarms", common::Object::array(std::move(rentAlarms)));
    out.set("deposits_from", place.depositsFrom);
    out.set("open_period", place.openPeriod);
    out.set("overdue", place.overdue);
    return out;
  }

  uint64_t journalLast() {
    return teller.withBank([](engine::Bank& bank, int64_t) { return bank.journal().last(); });
  }
};

StatusPage::StatusPage(Teller& teller, const LedgerLink* ledger) : server_(std::make_unique<Server>(teller, ledger)) {}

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
    if (server->ledger != nullptr) {
      status.set("ledger", server->ledgerStatus());
    }
    return status;
  };
  auto& registry = MetricsRegistry::Global();
  server_->process = core::RegisterProcessMetrics(registry);
  server_->collector = ScopedMetricsCollector(registry, [server = server_.get()](MetricsRegistry& metrics) {
    metrics.Counter("pp_bank_journal_last", "The journal's last position: one per entry written.")
        .Mirror(server->journalLast());
    if (server->ledger == nullptr) {
      return;
    }
    const LedgerState state = server->ledger->state();
    metrics.Gauge("pp_bank_ledger_stopped", "1 while the ledger link is stopped for the operator, else 0.")
        .Set(state.stop.empty() ? 0.0 : 1.0);
    metrics
        .Gauge("pp_bank_ledger_pieces_stopped",
               "The ledger link's pieces stopped on a doubt of their own (the deposits, returns, anchor, payouts, "
               "close), the others stepping on.")
        .Set(static_cast<double>(state.stopped.size()));
    metrics.Gauge("pp_bank_deposits_pending", "Deposits in the vault not final yet, at the last read.")
        .Set(static_cast<double>(state.pending));
    metrics.Counter("pp_bank_ledger_read_errors", "Reads of the chain that failed, each tried again.")
        .Mirror(state.readErrors);
    metrics.Gauge("pp_bank_records_pending", "The bank's returns and commitments not in a block yet.")
        .Set(static_cast<double>(state.recordsPending));
    metrics.Counter("pp_bank_records_refused", "Records of the bank's the chain refused: an alarm.")
        .Mirror(state.refused);
    metrics.Gauge("pp_bank_challenges_open", "Challenges of the bank's bond open, answered or not.")
        .Set(static_cast<double>(state.challengesOpen));
    metrics
        .Gauge("pp_bank_challenge_alarms",
               "Challenges the bank can't answer or is running out of time on: an alarm above 0.")
        .Set(static_cast<double>(state.challengeAlarms.size()));
    metrics.Gauge("pp_bank_closed", "1 once the bank is closed (its vault closed, its bond released), else 0.")
        .Set(state.closed ? 1.0 : 0.0);
    metrics.Gauge("pp_bank_ledger_balance", "The ledger account's balance: it pays the rent ahead and every fee.")
        .Set(static_cast<double>(state.ledgerBalance));
    metrics
        .Gauge("pp_bank_rent_alarms",
               "The bank's accounts short of the rent the series needs, or the ledger account short: an alarm above 0.")
        .Set(static_cast<double>(state.rentAlarms.size()));
  });
  core::StatusHttpBind bind;
  bind.host = options.host;
  bind.port = options.port;
  core::StatusHttpAuthConfig auth;
  auth.bearer_token = options.token;
  if (auto started = server_->http.Start(bind, std::move(auth), std::move(host)); !started) {
    server_->process = {};
    server_->collector = {};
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
  server_->collector = {};
  server_->process = {};
  server_->started = false;
}

} // namespace pp::bank::host
