#include "bank/host/LedgerLink.h"

#include "bank/host/BankNode.h"

#include "OutsideText.h"

#include "common/Logger.h"
#include "common/ThreadExecutor.h"

#include <exception>
#include <map>
#include <optional>

namespace pp::bank::host {

namespace {

logging::Logger ledgerLog() {
  return logging::getLogger("bank.ledger");
}

} // namespace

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
  auto key = ledgerKeyOf(settings, ledgerSeed);
  if (!key) {
    return key.error();
  }
  auto client = LedgerClient::open(node, settings, key.value().genesisHash);
  if (!client) {
    return client.error();
  }
  auto link = std::make_unique<LedgerLink>(teller, client.value()->view(), settings.relay, std::move(key.value()),
                                           settings.rentWeeks);
  link->client_ = std::move(client.value());
  link->stepper_ = std::make_unique<Stepper>(*link, settings.step);
  return link;
}

LedgerLink::LedgerLink(Teller& teller, chain::ChainView& chain, std::string relay, std::optional<LedgerKey> key,
                       uint64_t rentWeeks)
    : teller_(teller),
      chain_(chain),
      binding_(std::make_unique<chain::Binding>(
          chain, teller.withBank([](engine::Bank& bank, int64_t) { return bank.book().config().vault; }))),
      key_(std::move(key)),
      rentWeeks_(rentWeeks) {
  state_.relay = std::move(relay);
}

LedgerLink::~LedgerLink() {
  // The stepper first, so no step runs on the binding or the client as they go.
  stepper_.reset();
  answers_.reset();
  rent_.reset();
  closing_.reset();
  payouts_.reset();
  anchor_.reset();
  returns_.reset();
  binding_.reset();
  client_.reset();
}

LedgerState LedgerLink::step() {
  try {
    return stepOnce();
  } catch (const std::exception& e) {
    std::lock_guard lock(mutex_);
    state_.stop = std::string("a step failed: ") + e.what();
    ledgerLog().error << "the ledger link stops until a restart: " << outsideText(state_.stop);
    return state_;
  }
}

LedgerState LedgerLink::stepOnce() {
  if (!state().stop.empty()) {
    return state();
  }
  // A doubt about the chain stops every piece (DESIGN § 2, "Stop, don't guess"): the checked status's stop.
  if (auto status = chain_.status(); status && !status.value().stop.empty()) {
    std::lock_guard lock(mutex_);
    state_.stop = status.value().stop;
    ledgerLog().error << "the ledger link stops until a restart: " << outsideText(state_.stop);
    return state_;
  }
  // The book places its own clock on slots by the chain's scale, checked against the proven config before any piece
  // reads: a config not read is the whole step's failed read, tried again next step, so no piece runs on a scale not
  // checked; a scale that is not the chain's places every period wrong, so it stops every piece.
  auto config = chain_.config();
  if (!config) {
    std::lock_guard lock(mutex_);
    ++state_.readErrors;
    state_.lastError = "the chain's config: " + config.error().message;
    ledgerLog().warning << "the ledger: " << outsideText(state_.lastError);
    return state_;
  }
  const engine::SlotClock clock =
      teller_.withBank([](engine::Bank& bank, int64_t) { return bank.book().periods().clock(); });
  if (auto scale = chain::slotScaleStop(clock, config.value()); !scale.empty()) {
    std::lock_guard lock(mutex_);
    state_.stop = std::move(scale);
    ledgerLog().error << "the ledger link stops until a restart: " << state_.stop;
    return state_;
  }
  const auto stopped = state().stopped;
  const auto isStopped = [&](const char* piece) { return stopped.count(piece) > 0; };

  // The deposits, a piece of their own: what they wait for waits by the book (a period closes once they are read).
  std::optional<chain::BindingTick> tick;
  std::string failed;
  // Stopped, the deposits are not read, nor their newest read back: within a run the checked view sees a final block
  // rewound (the status's stop), and after a restart the read-back runs again first.
  if (!isStopped(PIECE_DEPOSITS)) {
    const auto ask =
        teller_.withBank([](engine::Bank& bank, int64_t nowMs) { return chain::Binding::plan(bank.book(), nowMs); });
    auto read = binding_->read(ask);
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
  }
  // A deposits' stop that doubts the chain or the bank's ledger key (a final deposit read back changed) stops every
  // piece, before any writes from this book.
  if (tick && tick->everyPiece) {
    std::lock_guard lock(mutex_);
    state_.stop = tick->stop;
    ledgerLog().error << "the ledger link stops until a restart: " << outsideText(state_.stop);
    return state_;
  }
  // The records, the deposits read or stopped: a return or a commitment is built from what the book holds after them,
  // and what waits for the deposits waits by the book.
  Records records = stepRecords(stopped);
  std::lock_guard lock(mutex_);
  if (!failed.empty()) {
    records.failed.insert(records.failed.begin(), failed);
  }
  if (tick) {
    state_.pending = tick->pending.size();
    if (!tick->stop.empty()) {
      records.stops.emplace_back(PIECE_DEPOSITS, tick->stop);
    } else if (tick->deposits > 0 || tick->closed) {
      ledgerLog().info << "the ledger: " << tick->deposits << " deposits accounted for"
                       << (tick->closed ? ", period " + std::to_string(*tick->closed) + " closed" : "");
    }
  }
  for (const auto& [piece, why] : records.stops) {
    if (state_.stopped.emplace(piece, why).second) {
      ledgerLog().error << "the ledger link's " << piece << " stop until a restart: " << outsideText(why);
    }
  }
  if (!records.failed.empty()) {
    ++state_.readErrors;
    state_.lastError = records.failed.front();
    for (const std::string& f : records.failed) {
      ledgerLog().warning << "the ledger: " << outsideText(f);
    }
  }
  for (const chain::SendResult& sent : records.sent) {
    if (sent.sent == chain::Sent::Refused) {
      ++state_.refused;
      state_.lastRefusal = sent.message;
      ledgerLog().warning << "the ledger refused a record of the bank's: " << outsideText(sent.message);
    }
  }
  if (!records.stop.empty()) {
    state_.stop = records.stop;
    ledgerLog().error << "the ledger link stops until a restart: " << outsideText(state_.stop);
    return state_;
  }
  if (!records.read) {
    return state_;
  }
  state_.waits = records.waits;
  if (records.closed && !state_.closed) {
    ledgerLog().info << "the ledger: the bank is closed, its vault closed and its bond released";
  }
  state_.closed = records.closed;
  state_.recordsPending = records.pending;
  state_.finalized = records.finalized;
  state_.relayFinalized = records.relayFinalized;
  state_.followed = records.followed;
  state_.challengesOpen = records.challengesOpen;
  if (records.challengeAlarms != state_.challengeAlarms) {
    for (const std::string& alarm : records.challengeAlarms) {
      ledgerLog().error << "the ledger: " << outsideText(alarm);
    }
  }
  state_.challengeAlarms = std::move(records.challengeAlarms);
  state_.disputes = std::move(records.disputes);
  if (records.rent) {
    if (records.rent->alarms != state_.rentAlarms) {
      for (const std::string& alarm : records.rent->alarms) {
        ledgerLog().error << "the ledger: " << outsideText(alarm);
      }
    }
    state_.rent = records.rent->standing;
    state_.ledgerBalance = records.rent->ledgerBalance;
    state_.rentAlarms = records.rent->alarms;
  }
  return state_;
}

LedgerLink::Records LedgerLink::stepRecords(const std::map<std::string, std::string>& stopped) {
  Records out;
  if (!key_) {
    return out;
  }
  if (!anchor_) {
    const auto [series, vault] = teller_.withBank([](engine::Bank& bank, int64_t) {
      return std::make_pair(bank.book().config().series, bank.book().config().vault);
    });
    auto read = chain::readSigner(chain_, series, key_->publicKey, key_->secretKey);
    if (!read) {
      out.failed.push_back(read.error().message);
      return out;
    }
    if (!read.value().stop.empty() || !read.value().signer) {
      out.stop = read.value().stop;
      out.waits = read.value().waits;
      out.read = out.stop.empty();
      return out;
    }
    const chain::LedgerSigner& signer = *read.value().signer;
    returns_ = std::make_unique<chain::Returns>(chain_, vault, signer, key_->genesisHash);
    anchor_ = std::make_unique<chain::Anchor>(chain_, series, signer, key_->genesisHash);
    payouts_ = std::make_unique<chain::Payouts>(chain_, vault, signer, key_->genesisHash);
    answers_ = std::make_unique<chain::Answers>(chain_, series, signer, key_->genesisHash);
    rent_ = std::make_unique<chain::Rent>(chain_, series, signer, key_->genesisHash, rentWeeks_);
    closing_ = std::make_unique<chain::Closing>(chain_, series, signer, key_->genesisHash);
    std::lock_guard lock(mutex_);
    state_.ledgerAccount = signer.account;
  }

  // What a read concludes is journaled once its block is final (`chain::UntilFinal`).
  auto status = chain_.status();
  if (!status) {
    out.failed.push_back(status.error().message);
    out.pending = pendingRecords();
    return out;
  }
  out.read = true;
  const uint64_t finalized = status.value().finalized;
  out.finalized = finalized;
  out.relayFinalized = status.value().relayFinalized;

  // Each piece on its own (DESIGN § 2, "Stop, don't guess"): what one waits for, it waits for by the book; one's own
  // stop or failure leaves the others stepping, the answers above all. A stop for every piece ends the step.
  stepAnswers(out, finalized);
  if (!out.stop.empty()) {
    return out;
  }
  stepRent(out, finalized);
  // The returns first: a period's commitment waits for the returns of the deposits it counts.
  if (stopped.count(PIECE_RETURNS) == 0) {
    stepReturns(out, finalized);
  }
  // A stop for every piece (the bank's ledger key used without the bank) ends the step: nothing more is written.
  if (!out.stop.empty()) {
    return out;
  }
  if (stopped.count(PIECE_ANCHOR) == 0) {
    stepAnchor(out, finalized);
  }
  if (!out.stop.empty()) {
    return out;
  }
  // The payouts after: a withdrawal waits for the commitment that covers it.
  if (stopped.count(PIECE_PAYOUTS) == 0) {
    stepPayouts(out, finalized);
  }
  if (stopped.count(PIECE_CLOSE) == 0) {
    stepClosing(out, finalized);
  }
  for (const chain::RefusalWatch* watch : {&returnsWatch_, &anchorWatch_, &payoutsWatch_, &closingWatch_}) {
    for (std::string& dispute : watch->alarms()) {
      out.disputes.push_back(std::move(dispute));
    }
  }
  out.pending = pendingRecords();
  return out;
}

size_t LedgerLink::pendingRecords() {
  return teller_.withBank([](engine::Bank& bank, int64_t) { return bank.book().pendingRecords().size(); });
}

void LedgerLink::stepReturns(Records& out, uint64_t finalized) {
  const auto [plan, nowMs] = teller_.withBank(
      [](engine::Bank& bank, int64_t now) { return std::make_pair(chain::Returns::plan(bank.book()), now); });
  auto read = returns_->read(plan, nowMs / 1000);
  if (!read) {
    out.failed.push_back("the returns: " + read.error().message);
    return;
  }
  if (!read.value().stop.empty()) {
    if (read.value().everyPiece) {
      out.stop = read.value().stop;
    } else {
      out.stops.emplace_back(PIECE_RETURNS, read.value().stop);
    }
    return;
  }
  returnsFinal_.offer(read.value().at, chain::Concluded{read.value().settle, {}, {}});
  auto final = returnsFinal_.take(chain_, finalized);
  if (!final) {
    out.failed.push_back("the returns: " + final.error().message);
    return;
  }
  // What the newest read shows settled is not sent again while its block waits to be final.
  const std::vector<chain::Settle> shown = read.value().settle;
  read.value().settle = std::move(final.value().settle);
  returnsWatch_.settled(read.value().settle);
  auto toSend = teller_.withBank([&](engine::Bank& bank, int64_t now) {
    auto records = chain::Returns::apply(bank, read.value());
    if (records) {
      records.value() = chain::stillOpen(std::move(records.value()), shown, now / 1000);
    }
    return records;
  });
  if (!toSend) {
    out.failed.push_back("the returns: " + toSend.error().message);
    return;
  }
  if (disputed(returnsWatch_, toSend.value(), PIECE_RETURNS, out)) {
    return;
  }
  std::vector<chain::SendResult> results;
  for (chain::ReturnSent& sent : returns_->send(toSend.value())) {
    results.push_back(std::move(sent.result));
  }
  sentBy(returnsWatch_, toSend.value(), std::move(results), out);
}

void LedgerLink::stepAnchor(Records& out, uint64_t finalized) {
  auto read = anchor_->read();
  if (!read) {
    out.failed.push_back("the anchor: " + read.error().message);
    return;
  }
  if (!read.value().stop.empty()) {
    out.stops.emplace_back(PIECE_ANCHOR, read.value().stop);
    return;
  }
  auto [plan, nowMs] = teller_.withBank([&](engine::Bank& bank, int64_t now) {
    return std::make_pair(chain::Anchor::plan(bank.book(), read.value()), now);
  });
  out.waits = plan.waits;
  if (!plan.stop.empty()) {
    if (plan.everyPiece) {
      out.stop = plan.stop;
    } else {
      out.stops.emplace_back(PIECE_ANCHOR, plan.stop);
    }
    return;
  }
  auto built = anchor_->build(read.value(), plan, nowMs / 1000);
  if (!built) {
    out.failed.push_back("the anchor: " + built.error().message);
    return;
  }
  if (!built.value().stop.empty()) {
    out.stops.emplace_back(PIECE_ANCHOR, built.value().stop);
    return;
  }
  anchorFinal_.offer(read.value().at, chain::Concluded{plan.settle, {}, {}});
  auto final = anchorFinal_.take(chain_, finalized);
  if (!final) {
    out.failed.push_back("the anchor: " + final.error().message);
    return;
  }
  // What the newest read shows settled is not sent again while its block waits to be final.
  const std::vector<chain::Settle> shown = plan.settle;
  plan.settle = std::move(final.value().settle);
  anchorWatch_.settled(plan.settle);
  auto toSend = teller_.withBank([&](engine::Bank& bank, int64_t now) {
    auto records = chain::Anchor::apply(bank, plan, built.value());
    if (records) {
      records.value() = chain::stillOpen(std::move(records.value()), shown, now / 1000);
    }
    return records;
  });
  if (!toSend) {
    out.failed.push_back("the anchor: " + toSend.error().message);
    return;
  }
  if (disputed(anchorWatch_, toSend.value(), PIECE_ANCHOR, out)) {
    return;
  }
  sentBy(anchorWatch_, toSend.value(), anchor_->send(toSend.value()), out);
  if (built.value().commitment) {
    ledgerLog().info << "the ledger: period " << built.value().commitment->period << "'s commitment built, total "
                     << built.value().commitment->total;
  }
}

void LedgerLink::stepPayouts(Records& out, uint64_t finalized) {
  const auto [plan, nowMs] = teller_.withBank(
      [](engine::Bank& bank, int64_t now) { return std::make_pair(chain::Payouts::plan(bank.book()), now); });
  auto read = payouts_->read(plan, nowMs / 1000);
  if (!read) {
    out.failed.push_back("the payouts: " + read.error().message);
    return;
  }
  if (!read.value().stop.empty()) {
    out.stops.emplace_back(PIECE_PAYOUTS, read.value().stop);
    return;
  }
  if (out.waits.empty()) {
    out.waits = read.value().waits;
  }
  payoutsFinal_.offer(read.value().at, chain::Concluded{read.value().settle, read.value().withdrawn, {}});
  auto final = payoutsFinal_.take(chain_, finalized);
  if (!final) {
    out.failed.push_back("the payouts: " + final.error().message);
    return;
  }
  // What the newest read shows settled is not sent again while its block waits to be final.
  const std::vector<chain::Settle> shown = read.value().settle;
  read.value().settle = std::move(final.value().settle);
  read.value().withdrawn = std::move(final.value().withdrawn);
  payoutsWatch_.settled(read.value().settle);
  auto toSend = teller_.withBank([&](engine::Bank& bank, int64_t now) {
    auto records = chain::Payouts::apply(bank, read.value());
    if (records) {
      records.value() = chain::stillOpen(std::move(records.value()), shown, now / 1000);
    }
    return records;
  });
  if (!toSend) {
    out.failed.push_back("the payouts: " + toSend.error().message);
    return;
  }
  if (disputed(payoutsWatch_, toSend.value(), PIECE_PAYOUTS, out)) {
    return;
  }
  sentBy(payoutsWatch_, toSend.value(), payouts_->send(toSend.value()), out);
}

void LedgerLink::stepClosing(Records& out, uint64_t finalized) {
  const auto [plan, nowMs] = teller_.withBank(
      [](engine::Bank& bank, int64_t now) { return std::make_pair(chain::Closing::plan(bank.book()), now); });
  if (!plan.last) {
    return;
  }
  auto read = closing_->read(plan, nowMs / 1000);
  if (!read) {
    out.failed.push_back("the close: " + read.error().message);
    return;
  }
  if (!read.value().stop.empty()) {
    if (read.value().everyPiece) {
      out.stop = read.value().stop;
      return;
    }
    out.stops.emplace_back(PIECE_CLOSE, read.value().stop);
    return;
  }
  closingFinal_.offer(read.value().at, chain::Concluded{read.value().settle, {}, {}});
  auto final = closingFinal_.take(chain_, finalized);
  if (!final) {
    out.failed.push_back("the close: " + final.error().message);
    return;
  }
  // What the newest read shows settled is not sent again while its block waits to be final.
  const std::vector<chain::Settle> shown = read.value().settle;
  read.value().settle = std::move(final.value().settle);
  closingWatch_.settled(read.value().settle);
  auto toSend = teller_.withBank([&](engine::Bank& bank, int64_t now) {
    auto records = chain::Closing::apply(bank, read.value());
    if (records) {
      records.value() = chain::stillOpen(std::move(records.value()), shown, now / 1000);
    }
    return records;
  });
  if (!toSend) {
    out.failed.push_back("the close: " + toSend.error().message);
    return;
  }
  for (const chain::BuiltClosing& b : read.value().built) {
    ledgerLog().info << "the ledger: the close's record " << b.record.id << " built";
  }
  if (disputed(closingWatch_, toSend.value(), PIECE_CLOSE, out)) {
    return;
  }
  sentBy(closingWatch_, toSend.value(), closing_->send(toSend.value()), out);
  if (!read.value().waits.empty()) {
    out.waits = read.value().waits;
  }
  out.closed = read.value().closed;
}

void LedgerLink::stepRent(Records& out, uint64_t finalized) {
  const auto [plan, nowMs] = teller_.withBank(
      [](engine::Bank& bank, int64_t now) { return std::make_pair(chain::Rent::plan(bank.book()), now); });
  auto read = rent_->read(plan, nowMs / 1000);
  if (!read) {
    out.failed.push_back("the rent: " + read.error().message);
    return;
  }
  rentFinal_.offer(read.value().at, chain::Concluded{read.value().settle, {}, {}});
  auto final = rentFinal_.take(chain_, finalized);
  if (!final) {
    out.failed.push_back("the rent: " + final.error().message);
    return;
  }
  // What the newest read shows settled is not sent again while its block waits to be final.
  const std::vector<chain::Settle> shown = read.value().settle;
  read.value().settle = std::move(final.value().settle);
  rentWatch_.settled(read.value().settle);
  auto toSend = teller_.withBank([&](engine::Bank& bank, int64_t now) {
    auto records = chain::Rent::apply(bank, read.value());
    if (records) {
      records.value() = chain::stillOpen(std::move(records.value()), shown, now / 1000);
    }
    return records;
  });
  if (!toSend) {
    out.failed.push_back("the rent: " + toSend.error().message);
    return;
  }
  if (disputed(rentWatch_, toSend.value(), nullptr, out)) {
    return;
  }
  sentBy(rentWatch_, toSend.value(), rent_->send(toSend.value()), out);
  out.rent = std::move(read.value());
  for (std::string& alarm : rentWatch_.alarms()) {
    out.rent->alarms.push_back(std::move(alarm));
  }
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
    out.failed.push_back("the answers: " + step.error().message);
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
      out.failed.push_back("the answers: " + written.error().message);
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
    out.failed.push_back("the answers: " + read.error().message);
    return;
  }
  auto [plan, nowMs] = teller_.withBank([&](engine::Bank& bank, int64_t now) {
    return std::make_pair(chain::Answers::plan(bank.book(), read.value()), now);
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
    out.failed.push_back("the answers: " + final.error().message);
    return;
  }
  // What the newest read shows settled is not sent again while its block waits to be final.
  const std::vector<chain::Settle> shown = plan.settle;
  plan.settle = std::move(final.value().settle);
  plan.ended = std::move(final.value().ended);
  answersWatch_.settled(plan.settle);
  auto toSend = teller_.withBank([&](engine::Bank& bank, int64_t now) {
    auto records = chain::Answers::apply(bank, plan, built);
    if (records) {
      records.value() = chain::stillOpen(std::move(records.value()), shown, now / 1000);
    }
    return records;
  });
  if (!toSend) {
    out.failed.push_back("the answers: " + toSend.error().message);
    return;
  }
  for (const chain::AnswerBuilt& answer : built.answers) {
    ledgerLog().info << "the ledger: challenge " << answer.challenge << " answered";
  }
  if (disputed(answersWatch_, toSend.value(), nullptr, out)) {
    return;
  }
  sentBy(answersWatch_, toSend.value(), answers_->send(toSend.value()), out);
  for (std::string& alarm : answersWatch_.alarms()) {
    out.challengeAlarms.push_back(std::move(alarm));
  }
}

bool LedgerLink::disputed(chain::RefusalWatch& watch, const std::vector<engine::RecordEffect>& toSend,
                          const char* piece, Records& out) {
  bool stops = false;
  for (const chain::Disputed& d : watch.rebuilt(toSend)) {
    if (d.second && piece != nullptr && !stops) {
      out.stops.emplace_back(piece, d.why); // logged as the piece's stop
      stops = true;
      continue;
    }
    ledgerLog().error << "the ledger: " << outsideText(d.why); // every other, also past a stop
  }
  return stops;
}

void LedgerLink::sentBy(chain::RefusalWatch& watch, const std::vector<engine::RecordEffect>& records,
                        std::vector<chain::SendResult> results, Records& out) {
  watch.sent(records, results);
  watch.stepped();
  for (chain::SendResult& sent : results) {
    out.sent.push_back(std::move(sent));
  }
}

LedgerState LedgerLink::state() const {
  std::lock_guard lock(mutex_);
  return state_;
}

} // namespace pp::bank::host
