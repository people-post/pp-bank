#include "bank/host/LedgerLink.h"

#include "bank/host/BankNode.h"

#include "bank/chain/ClientChainView.h"

#include "common/Logger.h"
#include "crypto/MlDsa.h"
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

Roe<std::unique_ptr<LedgerLink>> LedgerLink::start(Teller& teller, BankNode& node, const LedgerSettings& settings,
                                                   const std::string& ledgerSeed) {
  auto genesis = genesisHashBytes(settings.genesisHash);
  if (!genesis) {
    return genesis.error();
  }
  auto pair = crypto::MlDsa::GenerateKeyPairFromSeed(crypto::ByteVector(ledgerSeed.begin(), ledgerSeed.end()));
  if (!pair) {
    return Error("the ledger key: " + pair.error().message);
  }
  LedgerKey key{std::string(pair->public_key.begin(), pair->public_key.end()),
                std::string(pair->secret_key.begin(), pair->secret_key.end()), genesis.value()};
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
  auto link = std::make_unique<LedgerLink>(teller, *parts->view, settings.relay, std::move(key));
  link->client_ = std::move(parts);
  link->stepper_ = std::make_unique<Stepper>(*link, settings.step);
  return link;
}

LedgerLink::LedgerLink(Teller& teller, chain::ChainView& chain, std::string relay, std::optional<LedgerKey> key)
    : teller_(teller),
      chain_(chain),
      binding_(std::make_unique<chain::Binding>(
          chain, teller.withBank([](engine::Bank& bank, int64_t) { return bank.book().config().vault; }))),
      key_(std::move(key)) {
  state_.relay = std::move(relay);
}

LedgerLink::~LedgerLink() {
  // The stepper first, so no step runs on the binding or the client as they go.
  stepper_.reset();
  answers_.reset();
  payouts_.reset();
  anchor_.reset();
  returns_.reset();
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
  // The records once the deposits are read: a return or a commitment is built from what the book holds after them.
  std::optional<Records> records;
  if (tick && tick->stop.empty()) {
    records = stepRecords();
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
  if (!records) {
    return state_;
  }
  state_.waits = records->waits;
  state_.recordsPending = records->pending;
  state_.followed = records->followed;
  state_.challengesOpen = records->challengesOpen;
  if (records->challengeAlarms != state_.challengeAlarms) {
    for (const std::string& alarm : records->challengeAlarms) {
      ledgerLog().error << "the ledger: " << alarm;
    }
  }
  state_.challengeAlarms = std::move(records->challengeAlarms);
  for (const chain::SendResult& sent : records->sent) {
    if (sent.sent == chain::Sent::Refused) {
      ++state_.refused;
      state_.lastRefusal = sent.message;
      ledgerLog().warning << "the ledger refused a record of the bank's: " << sent.message;
    }
  }
  if (!records->failed.empty()) {
    ++state_.readErrors;
    state_.lastError = records->failed;
    ledgerLog().warning << "the ledger: " << records->failed;
  }
  if (!records->stop.empty()) {
    state_.stop = records->stop;
    ledgerLog().error << "the ledger link stops until a restart: " << state_.stop;
  }
  return state_;
}

LedgerLink::Records LedgerLink::stepRecords() {
  Records out;
  if (!key_) {
    return out;
  }
  const auto countPending = [&] {
    out.pending = teller_.withBank([](engine::Bank& bank, int64_t) { return bank.book().pendingRecords().size(); });
  };
  if (!anchor_) {
    const auto [series, vault] = teller_.withBank([](engine::Bank& bank, int64_t) {
      return std::make_pair(bank.book().config().series, bank.book().config().vault);
    });
    auto read = chain::readSigner(chain_, series, key_->publicKey, key_->secretKey);
    if (!read) {
      out.failed = read.error().message;
      return out;
    }
    if (!read.value().stop.empty() || !read.value().signer) {
      out.stop = read.value().stop;
      out.waits = read.value().waits;
      return out;
    }
    const chain::LedgerSigner& signer = *read.value().signer;
    returns_ = std::make_unique<chain::Returns>(chain_, vault, signer, key_->genesisHash);
    anchor_ = std::make_unique<chain::Anchor>(chain_, series, signer, key_->genesisHash);
    payouts_ = std::make_unique<chain::Payouts>(chain_, vault, signer, key_->genesisHash);
    answers_ = std::make_unique<chain::Answers>(chain_, series, signer, key_->genesisHash);
    std::lock_guard lock(mutex_);
    state_.ledgerAccount = signer.account;
  }

  // What a read concludes is journaled once its block is final (`chain::UntilFinal`).
  auto status = chain_.status();
  if (!status) {
    out.failed = status.error().message;
    countPending();
    return out;
  }
  const uint64_t finalized = status.value().finalized;
  const auto onceFinal = [&](chain::UntilFinal& held, const chain::ReadAt& at, chain::Concluded concluded) {
    held.offer(at, std::move(concluded));
    return held.take(chain_, finalized);
  };

  stepAnswers(out, finalized);
  if (!out.stop.empty()) {
    return out;
  }

  // The returns first: a period's commitment waits for the returns of the deposits it counts.
  const auto [returnsPlan, returnsNowMs] = teller_.withBank(
      [](engine::Bank& bank, int64_t nowMs) { return std::make_pair(chain::Returns::plan(bank.book()), nowMs); });
  auto returnsRead = returns_->read(returnsPlan, returnsNowMs / 1000);
  if (!returnsRead) {
    out.failed = returnsRead.error().message;
    countPending();
    return out;
  }
  if (!returnsRead.value().stop.empty()) {
    out.stop = returnsRead.value().stop;
    return out;
  }
  auto returnsFinal = onceFinal(returnsFinal_, returnsRead.value().at, {returnsRead.value().settle, {}});
  if (!returnsFinal) {
    out.failed = returnsFinal.error().message;
    countPending();
    return out;
  }
  returnsRead.value().settle = std::move(returnsFinal.value().settle);
  auto returnsToSend = teller_.withBank([&](engine::Bank& bank, int64_t nowMs) {
    auto records = chain::Returns::apply(bank, returnsRead.value());
    if (records) {
      records.value() = chain::stillOpen(std::move(records.value()), nowMs / 1000);
    }
    return records;
  });
  if (!returnsToSend) {
    out.failed = returnsToSend.error().message;
    countPending();
    return out;
  }
  for (const chain::ReturnSent& sent : returns_->send(returnsToSend.value())) {
    out.sent.push_back(sent.result);
  }

  auto anchorRead = anchor_->read();
  if (!anchorRead) {
    out.failed = anchorRead.error().message;
    countPending();
    return out;
  }
  auto [plan, anchorNowMs] = teller_.withBank([&](engine::Bank& bank, int64_t nowMs) {
    return std::make_pair(chain::Anchor::plan(bank.book(), anchorRead.value()), nowMs);
  });
  out.waits = plan.waits;
  if (!plan.stop.empty()) {
    out.stop = plan.stop;
    return out;
  }
  auto built = anchor_->build(anchorRead.value(), plan, anchorNowMs / 1000);
  if (!built) {
    out.failed = built.error().message;
    countPending();
    return out;
  }
  if (!built.value().stop.empty()) {
    out.stop = built.value().stop;
    return out;
  }
  auto anchorFinal = onceFinal(anchorFinal_, anchorRead.value().at, {plan.settle, {}});
  if (!anchorFinal) {
    out.failed = anchorFinal.error().message;
    countPending();
    return out;
  }
  plan.settle = std::move(anchorFinal.value().settle);
  auto commitsToSend = teller_.withBank([&](engine::Bank& bank, int64_t nowMs) {
    auto records = chain::Anchor::apply(bank, plan, built.value());
    if (records) {
      records.value() = chain::stillOpen(std::move(records.value()), nowMs / 1000);
    }
    return records;
  });
  if (!commitsToSend) {
    out.failed = commitsToSend.error().message;
    countPending();
    return out;
  }
  for (const chain::SendResult& sent : anchor_->send(commitsToSend.value())) {
    out.sent.push_back(sent);
  }
  if (built.value().commitment) {
    ledgerLog().info << "the ledger: period " << built.value().commitment->period << "'s commitment built, total "
                     << built.value().commitment->total;
  }

  // The payouts last: a withdrawal waits for the commitment that covers it.
  const auto [payoutsPlan, payoutsNowMs] = teller_.withBank(
      [](engine::Bank& bank, int64_t nowMs) { return std::make_pair(chain::Payouts::plan(bank.book()), nowMs); });
  auto payoutsRead = payouts_->read(payoutsPlan, payoutsNowMs / 1000);
  if (!payoutsRead) {
    out.failed = payoutsRead.error().message;
    countPending();
    return out;
  }
  if (!payoutsRead.value().stop.empty()) {
    out.stop = payoutsRead.value().stop;
    return out;
  }
  if (out.waits.empty()) {
    out.waits = payoutsRead.value().waits;
  }
  auto payoutsFinal =
      onceFinal(payoutsFinal_, payoutsRead.value().at, {payoutsRead.value().settle, payoutsRead.value().withdrawn});
  if (!payoutsFinal) {
    out.failed = payoutsFinal.error().message;
    countPending();
    return out;
  }
  payoutsRead.value().settle = std::move(payoutsFinal.value().settle);
  payoutsRead.value().withdrawn = std::move(payoutsFinal.value().withdrawn);
  auto payoutsToSend = teller_.withBank([&](engine::Bank& bank, int64_t nowMs) {
    auto records = chain::Payouts::apply(bank, payoutsRead.value());
    if (records) {
      records.value() = chain::stillOpen(std::move(records.value()), nowMs / 1000);
    }
    return records;
  });
  if (!payoutsToSend) {
    out.failed = payoutsToSend.error().message;
    countPending();
    return out;
  }
  for (const chain::SendResult& sent : payouts_->send(payoutsToSend.value())) {
    out.sent.push_back(sent);
  }
  countPending();
  return out;
}

void LedgerLink::stepAnswers(Records& out, uint64_t finalized) {
  // The follower first: the challenges the final blocks opened, journaled with the position read to.
  const auto journaledAt = teller_.withBank([](engine::Bank& bank, int64_t) {
    const auto& followed = bank.book().followed();
    return followed ? std::optional<chain::Position>(chain::Position{followed->first, followed->second}) : std::nullopt;
  });
  const uint64_t journaled = journaledAt ? journaledAt->height : 0;
  const std::optional<chain::Position> at = followAt_ && followAt_->height >= journaled ? followAt_ : journaledAt;
  auto step = answers_->follow(at);
  if (!step) {
    out.failed = step.error().message;
    return;
  }
  if (!step.value().stop.empty()) {
    out.stop = step.value().stop;
    return;
  }
  const chain::Position& to = step.value().to;
  const bool found = !step.value().challenges.empty();
  if (to.height > journaled && (found || to.height - journaled >= chain::Answers::JOURNAL_EVERY)) {
    auto written = teller_.withBank(
        [&](engine::Bank& bank, int64_t) { return bank.followed(to.height, to.hash, step.value().challenges); });
    if (!written) {
      out.failed = written.error().message;
      return;
    }
    for (const uint64_t id : step.value().challenges) {
      ledgerLog().warning << "the ledger: challenge " << id << " opened on the bank's bond";
    }
  }
  followAt_ = to;
  out.followed = to.height;

  const auto open = teller_.withBank([](engine::Bank& bank, int64_t) { return bank.book().challenges(); });
  out.challengesOpen = open.size();
  if (open.empty()) {
    return;
  }
  auto read = answers_->read(open);
  if (!read) {
    out.failed = read.error().message;
    return;
  }
  auto [plan, nowMs] = teller_.withBank([&](engine::Bank& bank, int64_t nowMs) {
    return std::make_pair(chain::Answers::plan(bank.book(), read.value()), nowMs);
  });
  const chain::AnswersBuilt built = answers_->build(read.value(), plan, nowMs / 1000);
  for (const auto& alarms : {plan.alarms, built.cannot}) {
    for (const chain::ChallengeAlarm& alarm : alarms) {
      out.challengeAlarms.push_back("challenge " + std::to_string(alarm.challenge) + ": " + alarm.why);
    }
  }
  answersFinal_.offer(read.value().at, chain::Concluded{plan.settle, {}, plan.ended});
  auto final = answersFinal_.take(chain_, finalized);
  if (!final) {
    out.failed = final.error().message;
    return;
  }
  plan.settle = std::move(final.value().settle);
  plan.ended = std::move(final.value().ended);
  auto toSend = teller_.withBank([&](engine::Bank& bank, int64_t now) {
    auto records = chain::Answers::apply(bank, plan, built);
    if (records) {
      records.value() = chain::stillOpen(std::move(records.value()), now / 1000);
    }
    return records;
  });
  if (!toSend) {
    out.failed = toSend.error().message;
    return;
  }
  for (const chain::AnswerBuilt& answer : built.answers) {
    ledgerLog().info << "the ledger: challenge " << answer.challenge << " answered";
  }
  for (const chain::SendResult& sent : answers_->send(toSend.value())) {
    out.sent.push_back(sent);
  }
}

LedgerState LedgerLink::state() const {
  std::lock_guard lock(mutex_);
  return state_;
}

} // namespace pp::bank::host
