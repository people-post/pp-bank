#include "bank/engine/Bank.h"

#include "bank/contract/Encoding.h"
#include "bank/contract/Receipt.h"
#include "bank/engine/PeriodTree.h"

#include "common/ValueJson.h"
#include "ledger/program/Owner.h"

namespace pp::bank::engine {

namespace {

using contract::AccountId;
using contract::base64Url;
using contract::CallName;
using contract::decimal;
using contract::Refusal;

Answer refusal(Refusal code, std::string detail = {}) {
  return refusalAnswer(Refused(code, std::move(detail)));
}

Answer ok(const common::Object& body) {
  return Answer{200, common::DumpJson(body)};
}

/** Whether a leg's leaf is `account`'s, or a hold it is party to. */
bool partyTo(const Book& book, const LegEffect& leg, const AccountId& account) {
  if (leg.leaf.kind == LeafRef::Kind::Account) {
    return leg.leaf.account == account.bytes();
  }
  if (leg.leaf.kind == LeafRef::Kind::Hold) {
    const Hold* h = book.hold(leg.leaf.hold);
    return h && (h->terms.payer == account || h->terms.payee == account);
  }
  return false;
}

/** A committed period as `anchors` and `proof` show it. */
common::Object commitmentOf(const Book& book, uint64_t period, const ClosedPeriod& closed) {
  common::Object out;
  out.set("period", decimal(period));
  out.set("root", base64Url(closed.root->hash));
  out.set("total", decimal(closed.root->total));
  out.set("depth", decimal(closed.root->depth));
  out.set("last_sequence", decimal(closed.lastSequence));
  out.set("deposits", decimal(book.closedDeposits(period).value_or(0)));
  return out;
}

/**
 * `proof` (pp-specs contracts/bank CALLS, FORMATS § 6): each of `account`'s leaves in `period`'s committed tree, its own
 * and each hold it is party to, opened with its path, and the commitment. Only a commitment in a final block counts: a
 * period not committed yet is `busy`, one no longer kept a request for nothing (`invalid_request`).
 */
Answer proofOf(const Book& book, const AccountId& account, uint64_t period) {
  const std::string what = "proof: period " + std::to_string(period);
  if (!book.config().closesByChain) {
    return refusal(Refusal::Unsupported, "proof: the bank commits to no ledger");
  }
  if (book.lastClosed() && period + book.kept() <= *book.lastClosed()) {
    return refusal(Refusal::InvalidRequest, what + " is no longer kept");
  }
  if (!book.includedAt(recordId(RecordKind::Commit, objectOf(period)))) {
    return refusal(Refusal::Busy, what + " is not committed yet");
  }
  const auto closed = book.closedPeriod(period);
  if (!closed) {
    return refusal(Refusal::InvalidRequest, what + " is no longer kept");
  }
  auto tree = periodTree(*closed);
  if (!tree || !closed->root) {
    return refusal(Refusal::Busy, what + ": its tree doesn't build");
  }
  std::vector<common::Value> leaves;
  for (const OwnedLeaf& leaf : closed->leaves) {
    if (leaf.ids().accountId != account.bytes() && leaf.ids().payerId != account.bytes()) {
      continue;
    }
    const auto index = indexOf(tree.value(), leaf.key());
    if (!index) {
      continue;
    }
    std::vector<common::Value> credits;
    for (const auto& [id, amount] : leaf.credits()) {
      common::Object credit;
      credit.set("id", base64Url(id));
      credit.set("amount", decimal(amount));
      credits.push_back(common::ObjectValue(std::move(credit)));
    }
    common::Object out;
    out.set("key", base64Url(leaf.key()));
    out.set("salt", base64Url(leaf.salt()));
    out.set("amount", decimal(leaf.amount()));
    out.set("debited", decimal(leaf.debited()));
    out.set("last_auth", base64Url(leaf.lastAuth()));
    out.set("credited_before", decimal(leaf.creditedBefore()));
    out.set("content", base64Url(leaf.content()));
    out.set("credits", common::Object::array(std::move(credits)));
    out.set("path", base64Url(tree.value().path(*index).encode()));
    leaves.push_back(common::ObjectValue(std::move(out)));
  }
  common::Object out;
  out.set("leaves", common::Object::array(std::move(leaves)));
  out.set("commitment", commitmentOf(book, period, *closed));
  return ok(out);
}

} // namespace

Answer refusalAnswer(const Refused& refused) {
  common::Object body;
  body.set("error", std::string(contract::codeOf(refused.code)));
  if (refused.code == Refusal::StaleDebit) {
    body.set("period", decimal(refused.period));
    body.set("amount", decimal(refused.amount));
    body.set("debited", decimal(refused.debited));
    body.set("last_auth", base64Url(refused.lastAuth));
  }
  if (refused.code == Refusal::Busy && refused.retryAfterS > 0) {
    body.set("retry_after_s", decimal(refused.retryAfterS));
  }
  return Answer{contract::statusOf(refused.code), common::DumpJson(body)};
}

ResultOrError<std::unique_ptr<Bank>, RoeErrorBase> Bank::open(BankConfig config, Book book,
                                                              std::unique_ptr<Journal> journal) {
  if (!journal) {
    return RoeErrorBase("bank: no journal");
  }
  if (auto replayed = journal->replay(book); !replayed) {
    return replayed.error();
  }
  return std::unique_ptr<Bank>(new Bank(std::move(config), std::move(book), std::move(journal)));
}

Answer Bank::anchors() const {
  // Newest first: each closed period whose commitment is in a final block, the bank's root (the anchor checked it).
  std::vector<common::Value> out;
  const auto last = book_.lastClosed();
  for (uint64_t back = 0; last && back < book_.kept() && back <= *last; ++back) {
    const uint64_t p = *last - back;
    const auto closed = book_.closedPeriod(p);
    if (!closed) {
      break;
    }
    if (closed->root && book_.includedAt(recordId(RecordKind::Commit, objectOf(p)))) {
      common::Object anchor = commitmentOf(book_, p, *closed);
      anchor.set("final", false);
      out.push_back(common::ObjectValue(std::move(anchor)));
    }
  }
  common::Object body;
  body.set("anchors", common::Object::array(std::move(out)));
  return ok(body);
}

Answer Bank::handle(std::string_view call, std::string_view body, int64_t nowMs) {
  const auto name = contract::callNamed(call);
  if (!name) {
    return refusal(Refusal::Unsupported, "no such call");
  }
  switch (*name) {
    case CallName::Describe:
      return describe();
    case CallName::Anchors:
      return anchors();
    case CallName::Watch:
      // Amp's alone: the host keeps its channel.
      return refusal(Refusal::Unsupported, "watch: Amp only");
    default:
      return signedCall(*name, body, nowMs);
  }
}

Answer Bank::describe() const {
  const auto& c = book_.config();
  common::Object out;
  out.set("profile", std::string("small"));
  out.set("token", std::string("pp_credit"));
  out.set("network", config_.network);
  out.set("audience", config_.audience);
  out.set("series", decimal(c.series));
  out.set("vault", decimal(c.vault));
  out.set("bond", decimal(config_.bond));
  out.set("receipt_keys",
          common::Object::array({common::Value(base64Url(std::string(1, '\x01') + config_.receiptPublicKey))}));
  out.set("period_s", decimal(config_.periodS));
  out.set("deadline_s", decimal(config_.deadlineS));
  out.set("grace_s", decimal(config_.graceS));
  out.set("cap", decimal(c.cap));
  common::Object fees;
  for (const auto call : {CallName::Transfer, CallName::Hold, CallName::Capture, CallName::Release, CallName::Refund,
                          CallName::Withdraw, CallName::Move}) {
    fees.set(std::string(contract::nameOf(call)), decimal(c.feeOf(call)));
  }
  out.set("fees", common::ObjectValue(std::move(fees)));
  out.set("least_deposit", decimal(config_.leastDeposit));
  out.set("open_refs", decimal(book_.config().openRefs));
  out.set("hold_max_slots", decimal(book_.holdMaxSlots()));
  out.set("provider", config_.provider);
  return ok(out);
}

Answer Bank::signedCall(CallName name, std::string_view body, int64_t nowMs) {
  // 1–3: the sign version, the audience (this bank's) and the request's form.
  auto read = contract::SignedCall::fromJson(name, body, config_.audience);
  if (!read) {
    return refusal(read.error().GetCode(), read.error().message);
  }
  const auto& call = read.value();
  // 4: the time window, the account, the signature.
  if (call.timestamp < nowMs - TIME_WINDOW_MS || call.timestamp > nowMs + TIME_WINDOW_MS) {
    return refusal(Refusal::StaleTimestamp);
  }
  const Account* account = book_.account(call.account);
  if (name == CallName::Open) {
    const auto& key = std::get<contract::OpenFields>(call.fields).publicKey;
    if (!call.accountMatchesOpenKey() || !call.verifies(key.substr(1))) {
      return refusal(Refusal::BadSignature);
    }
  } else if (!account) {
    return refusal(Refusal::UnknownAccount);
  } else if (!call.verifies(account->publicKey)) {
    return refusal(Refusal::BadSignature);
  }
  // 5: the ext area (no entry is understood yet).
  if (call.ext.HasUnknownCritical({})) {
    return refusal(Refusal::BankUpgradeRequired, "an unknown critical entry");
  }

  const auto period = book_.bookPeriod(nowMs);
  if (!period) {
    return refusal(Refusal::Busy, "before the series' first period");
  }
  switch (name) {
    case CallName::Open: {
      auto decided = book_.decideOpen(call, *period);
      if (!decided) {
        return refusalAnswer(decided.error());
      }
      if (!account) {
        if (auto written = journal_->append(decided.value()); !written) {
          return refusal(Refusal::Busy, written.error().message);
        }
        book_.apply(decided.value());
      }
      common::Object out;
      out.set("account", call.account.text());
      out.set("period", decimal(decided->period));
      return ok(out);
    }
    case CallName::Balance: {
      const auto b = book_.balances(call.account, *period);
      common::Object out;
      out.set("available", decimal(b.available));
      out.set("held", decimal(b.held));
      out.set("pending", decimal(b.pending));
      out.set("period", decimal(b.period));
      return ok(out);
    }
    case CallName::Statement: {
      const auto& f = std::get<contract::StatementFields>(call.fields);
      std::vector<common::Value> entries;
      bool more = false;
      for (const auto seq : book_.entriesOf(call.account)) {
        if (seq <= f.after) {
          continue;
        }
        if (entries.size() == f.limit) {
          more = true;
          break;
        }
        auto effect = journal_->entry(seq);
        if (!effect || !effect->has_value()) {
          return refusal(Refusal::Busy, "statement: an entry is missing");
        }
        auto parsed = common::ParseObject(receipt(**effect, call.account).json);
        entries.push_back(common::ObjectValue(std::move(parsed.value())));
      }
      common::Object out;
      out.set("entries", common::Object::array(std::move(entries)));
      out.set("more", more);
      return ok(out);
    }
    case CallName::DepositRef: {
      if (book_.closing()) {
        return refusal(Refusal::Frozen, "deposit_ref: the bank is closing");
      }
      const auto& f = std::get<contract::DepositRefFields>(call.fields);
      // Kept before it is answered: only the account can open a reference, so a deposit is credited by it.
      auto choice = book_.decideRef(call.account, f.refNonce);
      if (choice.keep) {
        if (auto written = journal_->append(*choice.keep); !written) {
          return refusal(Refusal::Busy, written.error().message);
        }
        book_.apply(*choice.keep);
      }
      common::Object out;
      out.set("vault", decimal(book_.config().vault));
      out.set("reference", base64Url(choice.reference));
      out.set("ref_nonce", base64Url(choice.nonce));
      return ok(out);
    }
    case CallName::Proof:
      return proofOf(book_, call.account, std::get<contract::ProofFields>(call.fields).period);
    default:
      return entryCall(call, nowMs);
  }
}

Answer Bank::entryCall(const contract::SignedCall& call, int64_t nowMs) {
  // 6: the idempotency key.
  const auto hash = Book::callHash(call);
  const auto key = std::visit(
      [](const auto& f) -> std::string {
        if constexpr (requires { f.key; }) {
          return f.key;
        } else {
          return {};
        }
      },
      call.fields);
  if (auto seen = book_.repeatOf(call.account, key, hash)) {
    if (!*seen) {
      return refusalAnswer(seen->error());
    }
    auto effect = journal_->entry(seen->value());
    if (!effect || !effect->has_value()) {
      return refusal(Refusal::Busy, "the first answer is missing");
    }
    return receipt(**effect, call.account);
  }
  // A hold's release signed ahead goes before any other entry on its leaf in its period.
  const auto* capture = std::get_if<contract::CaptureFields>(&call.fields);
  const auto* release = std::get_if<contract::ReleaseFields>(&call.fields);
  if (capture || release) {
    if (auto due = book_.dueRelease(capture ? capture->hold : release->hold, nowMs)) {
      if (auto done = commit(*due); !done) {
        return refusal(Refusal::Busy, done.error().message);
      }
    }
  }
  // 7: the call's own rules.
  auto decided = book_.decideEntry(call, nowMs);
  if (!decided) {
    return refusalAnswer(decided.error());
  }
  if (auto done = commit(decided.value()); !done) {
    return refusal(Refusal::Busy, done.error().message);
  }
  return receipt(decided.value(), call.account);
}

ResultOrError<void, RoeErrorBase> Bank::sign(EntryEffect& effect) const {
  for (size_t i = 0; i < effect.legs.size(); ++i) {
    auto statement = contract::legStatement(effect.entry, i, effect.legs[i].leg);
    if (!statement) {
      return RoeErrorBase("bank: no statement for a leg");
    }
    if (auto signedOk = statement->sign(config_.receiptSecretKey); !signedOk) {
      return signedOk.error();
    }
    effect.legs[i].statement = statement->encode();
  }
  return {};
}

ResultOrError<DepositEffect, RoeErrorBase> Bank::depositSeen(const SeenDeposit& deposit, int64_t nowMs) {
  auto decided = book_.decideSeen(deposit, nowMs);
  if (!decided) {
    return RoeErrorBase(decided.error().message);
  }
  DepositEffect effect = std::move(decided.value());
  if (effect.credit) {
    if (auto signedOk = sign(*effect.credit); !signedOk) {
      return signedOk.error();
    }
  }
  if (auto written = journal_->append(effect); !written) {
    return written.error();
  }
  book_.apply(effect);
  return effect;
}

ResultOrError<CloseEffect, RoeErrorBase> Bank::closePeriod(uint64_t due, uint64_t readSlot, int64_t nowMs) {
  auto decided = book_.decideClose(due, readSlot, nowMs);
  if (!decided) {
    return RoeErrorBase(decided.error().message);
  }
  if (auto written = journal_->append(decided.value()); !written) {
    return written.error();
  }
  book_.apply(decided.value());
  return decided.value();
}

ResultOrError<RecordEffect, RoeErrorBase> Bank::recordBuilt(RecordKind kind, std::string object, std::string bytes,
                                                            int64_t untilSec) {
  auto decided = book_.decideRecord(kind, std::move(object), std::move(bytes), untilSec);
  if (!decided) {
    return decided.error();
  }
  if (auto written = journal_->append(decided.value()); !written) {
    return written.error();
  }
  book_.apply(decided.value());
  return decided.value();
}

ResultOrError<WithdrawnEffect, RoeErrorBase> Bank::withdrawn(uint64_t seq, uint64_t payout) {
  auto decided = book_.decideWithdrawn(seq, payout);
  if (!decided) {
    return decided.error();
  }
  if (auto written = journal_->append(decided.value()); !written) {
    return written.error();
  }
  book_.apply(decided.value());
  return decided.value();
}

ResultOrError<FollowedEffect, RoeErrorBase> Bank::followed(uint64_t height, std::string hash,
                                                           std::vector<uint64_t> challenges) {
  auto decided = book_.decideFollowed(height, std::move(hash), std::move(challenges));
  if (!decided) {
    return decided.error();
  }
  if (auto written = journal_->append(decided.value()); !written) {
    return written.error();
  }
  book_.apply(decided.value());
  return decided.value();
}

ResultOrError<ClosingEffect, RoeErrorBase> Bank::closing(uint64_t last, int64_t nowMs) {
  auto decided = book_.decideClosing(last, nowMs);
  if (!decided) {
    return decided.error();
  }
  if (book_.closing()) {
    return decided.value();
  }
  if (auto written = journal_->append(decided.value()); !written) {
    return written.error();
  }
  book_.apply(decided.value());
  return decided.value();
}

ResultOrError<ChallengeEndedEffect, RoeErrorBase> Bank::challengeEnded(uint64_t account) {
  auto decided = book_.decideChallengeEnded(account);
  if (!decided) {
    return decided.error();
  }
  if (auto written = journal_->append(decided.value()); !written) {
    return written.error();
  }
  book_.apply(decided.value());
  return decided.value();
}

ResultOrError<SettledEffect, RoeErrorBase> Bank::recordSettled(uint64_t id, SettledEffect::Outcome outcome,
                                                               uint64_t height) {
  auto decided = book_.decideSettled(id, outcome, height);
  if (!decided) {
    return decided.error();
  }
  if (auto written = journal_->append(decided.value()); !written) {
    return written.error();
  }
  book_.apply(decided.value());
  return decided.value();
}

ResultOrError<void, RoeErrorBase> Bank::commit(EntryEffect& effect) {
  if (auto signedOk = sign(effect); !signedOk) {
    return signedOk;
  }
  if (auto written = journal_->append(effect); !written) {
    return written.error();
  }
  book_.apply(effect);
  return {};
}

ResultOrError<size_t, RoeErrorBase> Bank::tick(int64_t nowMs) {
  size_t applied = 0;
  for (const auto seq : book_.holdsWithReleaseAhead()) {
    if (auto due = book_.dueRelease(seq, nowMs)) {
      if (auto done = commit(*due); !done) {
        return done.error();
      }
      ++applied;
    }
  }
  return applied;
}

ResultOrError<uint64_t, RoeErrorBase> Bank::deposit(const AccountId& account, uint64_t number, uint64_t amount,
                                                    int64_t nowMs) {
  auto decided = book_.decideDeposit(account, number, amount, nowMs);
  if (!decided) {
    return RoeErrorBase(decided.error().message);
  }
  if (auto done = commit(decided.value()); !done) {
    return done.error();
  }
  return decided->entry.seq;
}

Answer Bank::receipt(const EntryEffect& effect, const AccountId& account) const {
  common::Object out;
  out.set("entry", base64Url(effect.entry.body()));
  std::vector<common::Value> legs;
  for (size_t i = 0; i < effect.legs.size(); ++i) {
    const auto& leg = effect.legs[i];
    if (!partyTo(book_, leg, account)) {
      continue;
    }
    common::Object one;
    one.set("index", static_cast<int64_t>(i));
    one.set("leg", base64Url(leg.leg.encode()));
    one.set("statement", base64Url(leg.statement));
    legs.push_back(common::ObjectValue(std::move(one)));
  }
  out.set("legs", common::Object::array(std::move(legs)));
  if (effect.newHold) {
    out.set("hold", decimal(effect.entry.seq));
    if (effect.newHold->payee == account) {
      out.set("hold_state", base64Url(effect.newHold->state));
      out.set("payer", effect.newHold->payer.text());
      out.set("expiry_slot", decimal(effect.newHold->expirySlot));
    }
  }
  return ok(out);
}

} // namespace pp::bank::engine
