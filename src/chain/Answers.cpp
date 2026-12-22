#include "bank/chain/Answers.h"

#include "bank/chain/Anchor.h"
#include "bank/chain/Proven.h"
#include "bank/chain/programs/Challenge.h"

#include "bank/contract/Receipt.h"

#include "ledger/ledger/AccountIds.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Owner.h"

#include <algorithm>

namespace pp::bank::chain {

namespace challenge = ledger::program::challenge;
namespace series = ledger::program::series;
namespace bond = ledger::program::bond;
namespace owned = ledger::program::owned;
using engine::RecordKind;
using engine::SettledEffect;
using ledger::program::BuiltIn;
using ledger::program::Leaf;

namespace {

/**
 * The chain's host for one `answer`, run dry (DESIGN § 2, "Answers, step by step", 4): it reads the challenge, its
 * bond and the series as proven, and takes every write, so the chain's own code says whether the answer holds.
 */
class DryHost final : public ledger::program::Host {
public:
  DryHost(const AnswersRead& read, const ChallengeRead& c, uint64_t caller)
      : read_(read), c_(c), caller_(caller), self_(viewOf(c.proven, *c.program)) {}

  uint64_t self() const override { return c_.account; }
  uint64_t caller() const override { return caller_; }
  bool callerIsSigner() const override { return true; }
  uint64_t value() const override { return 0; }
  ledger::program::Now now() const override {
    return ledger::program::Now{read_.at.height, read_.slot, read_.blockStartS, 0};
  }
  const ledger::program::Network& network() const override { return read_.network; }
  ledger::program::Roe<uint64_t> finalizedSlot() override { return refused("finalizedSlot"); }
  ledger::program::Roe<std::string> signerKey(uint32_t) override { return refused("signerKey"); }
  ledger::program::Roe<uint64_t> rentOf(const ledger::program::NewAccount&) override { return refused("rentOf"); }
  const ledger::ProgramAccount& state() const override { return *c_.program; }
  ledger::program::Roe<ledger::program::AccountView> readAccount(uint64_t id) override {
    if (id == c_.account) {
      return self_;
    }
    if (id == read_.bond) {
      return read_.bondView;
    }
    if (id == read_.series) {
      return read_.seriesView;
    }
    return refused("account " + std::to_string(id));
  }
  ledger::program::Roe<void> transfer(uint64_t, uint64_t, uint64_t) override { return {}; }
  ledger::program::Roe<void> setHeld(uint64_t) override { return {}; }
  ledger::program::Roe<void> writeStorage(std::string_view, uint64_t, std::string_view) override { return {}; }
  ledger::program::Roe<uint64_t> create(const ledger::program::NewAccount&) override { return refused("create"); }
  ledger::program::Roe<void> call(uint64_t id, uint16_t method, std::string_view, uint64_t) override {
    if (id != read_.bond || method != bond::M_ANSWERED) {
      return refused("a call to account " + std::to_string(id));
    }
    return {};
  }

private:
  static ledger::program::Error refused(const std::string& what) {
    return ledger::program::Error("the answer's check reads no " + what);
  }

  const AnswersRead& read_;
  const ChallengeRead& c_;
  uint64_t caller_;
  ledger::program::AccountView self_;
};

/** The challenge's own check of `answer`, run dry; empty when it holds. */
std::string checkByChain(const AnswersRead& read, const ChallengeRead& c, const challenge::Answer& answer,
                         uint64_t caller) {
  DryHost host(read, c, caller);
  auto ran = challenge::Program{}.call(host, challenge::M_ANSWER, answer.encode());
  return ran ? std::string() : ran.error().message;
}

/**
 * The key of the owned leaf a `holds` challenge holds the bank to, in the commitment's period: the statement's, or
 * with a target the last of its chain's keys from the statement's period on.
 */
std::vector<std::string> keysHeld(const challenge::Terms& t) {
  const challenge::Opening& o = t.opening;
  if (!o.target) {
    return {o.key};
  }
  return owned::chainKeys(o.target->ids, o.target->state, t.commitment.period - t.statementPeriod + 1);
}

const engine::OwnedLeaf* leafByKey(const engine::ClosedPeriod& period, const std::string& key) {
  const auto it = std::find_if(period.leaves.begin(), period.leaves.end(),
                               [&](const engine::OwnedLeaf& leaf) { return leaf.key() == key; });
  return it == period.leaves.end() ? nullptr : &*it;
}

/** The index of the leaf of `key` in `tree`; none when it holds none. */
std::optional<uint64_t> indexOf(const ledger::program::Tree& tree, const std::string& key) {
  const auto& leaves = tree.leaves();
  const auto it = std::find_if(leaves.begin(), leaves.end(), [&](const Leaf& leaf) { return leaf.key == key; });
  return it == leaves.end() ? std::nullopt : std::optional<uint64_t>(static_cast<uint64_t>(it - leaves.begin()));
}

/** The leaf of `key` in the commitment's period, opened (form 3), with no owner's say yet. */
Roe<challenge::Answer> ownedAnswer(const ledger::program::Tree& tree, const engine::OwnedLeaf& leaf) {
  auto list = owned::creditList(leaf.credits());
  auto index = indexOf(tree, leaf.key());
  if (!list || !index) {
    return RoeErrorBase("the leaf is not in its period's tree");
  }
  challenge::Answer a;
  a.form = challenge::Answer::Form::Owned;
  a.amount = leaf.amount();
  a.debited = leaf.debited();
  a.lastAuth = leaf.lastAuth();
  a.creditedBefore = leaf.creditedBefore();
  a.credits = owned::openingOf(list.value());
  a.content = leaf.content();
  a.path = tree.path(*index);
  return a;
}

/** The answer's candidates for a challenge, each checked by the chain next: the first that holds is sent. */
Roe<std::vector<challenge::Answer>> candidates(const ChallengeRead& c, const AnswerTask& task,
                                               const ledger::program::Tree& tree) {
  const challenge::Terms& t = c.terms;
  const challenge::Opening& o = t.opening;
  const engine::ClosedPeriod& period = *task.period;
  const std::string in = " in period " + std::to_string(period.period);

  if (o.kind == challenge::Kind::Included) {
    const std::string key = Leaf::statementKey(o.statement.domain, o.statement.sequence);
    const auto index = indexOf(tree, key);
    if (o.statement.domain != contract::STATEMENT_DOMAIN || !index ||
        tree.leaves()[*index].contentHash != o.statement.contentHash) {
      return RoeErrorBase("statement " + std::to_string(o.statement.sequence) + " is not the bank's" + in);
    }
    challenge::Answer a;
    a.form = challenge::Answer::Form::Path;
    a.contentHash = o.statement.contentHash;
    a.path = tree.path(*index);
    return std::vector<challenge::Answer>{std::move(a)};
  }

  if (o.kind == challenge::Kind::Credited || o.kind == challenge::Kind::Deposit) {
    owned::Ids payee;
    std::string creditId;
    if (o.kind == challenge::Kind::Deposit) {
      payee.accountId = o.deposit->accountId;
      creditId = owned::depositCreditId(o.deposit->vault, o.deposit->number);
    } else {
      payee = o.credit->purpose.payee;
      creditId = owned::authCreditId(o.lastAuth);
    }
    const auto leaf = std::find_if(period.leaves.begin(), period.leaves.end(), [&](const engine::OwnedLeaf& l) {
      return l.ids().accountId == payee.accountId && payee.keyFor(l.salt()) == l.key();
    });
    if (leaf == period.leaves.end()) {
      return RoeErrorBase("the payee's leaf is not the bank's" + in);
    }
    auto list = owned::creditList(leaf->credits());
    auto index = indexOf(tree, leaf->key());
    if (!list || !index) {
      return RoeErrorBase("the payee's leaf is not in its period's tree");
    }
    const auto entry = indexOf(list.value(), creditId);
    if (!entry) {
      return RoeErrorBase("the credit is not in the payee's leaf" + in);
    }
    challenge::Answer a;
    a.form = challenge::Answer::Form::Credited;
    a.salt = leaf->salt();
    a.amount = leaf->amount();
    a.debited = leaf->debited();
    a.lastAuth = leaf->lastAuth();
    a.creditedBefore = leaf->creditedBefore();
    a.content = leaf->content();
    a.path = tree.path(*index);
    a.creditAmount = list.value().leaves()[*entry].amount;
    a.creditPath = list.value().path(*entry);
    return std::vector<challenge::Answer>{std::move(a)};
  }

  // `holds`.
  if (!Leaf{o.key, {}, 0}.owned()) {
    return RoeErrorBase("it holds the bank to a service's own leaf, and the bank keeps none");
  }
  const std::vector<std::string> keys = keysHeld(t);
  const engine::OwnedLeaf* leaf = leafByKey(period, keys.back());
  if (leaf == nullptr) {
    return RoeErrorBase("the leaf it names is not the bank's" + in);
  }
  auto opened = ownedAnswer(tree, *leaf);
  if (!opened) {
    return opened.error();
  }
  if (leaf->debited() <= o.debited) {
    return std::vector<challenge::Answer>{std::move(opened.value())};
  }
  // Lowered since the statement: the owner's say, by whichever of the leaf's owners signed it.
  if (leaf->lastAuthorization().empty()) {
    return RoeErrorBase("the leaf was lowered and the bank holds no authorization for it");
  }
  auto auth = ledger::program::Authorization::decode(leaf->lastAuthorization());
  if (!auth) {
    return RoeErrorBase("the leaf's last authorization does not read: " + auth.error().message);
  }
  std::vector<challenge::Answer> out;
  for (const auto& [account, publicKey] : task.keys) {
    challenge::Answer a = opened.value();
    a.owner = challenge::OwnerProof{auth.value(), publicKey, leaf->lastAuthSalt(), leaf->ids()};
    out.push_back(std::move(a));
  }
  if (out.empty()) {
    return RoeErrorBase("the bank holds no key of the leaf's owners");
  }
  return out;
}

} // namespace

Roe<challenge::Answer> answerOf(const AnswersRead& read, const ChallengeRead& c, const AnswerTask& task,
                                uint64_t caller) {
  const engine::ClosedPeriod& period = *task.period;
  const std::string what = "period " + std::to_string(period.period);
  if (!period.fault.empty()) {
    return RoeErrorBase(what + ": " + period.fault);
  }
  auto tree = periodTree(period);
  if (!tree) {
    return RoeErrorBase(what + "'s tree: " + tree.error().message);
  }
  const series::Kept& k = c.terms.commitment;
  if (tree.value().root().hash != k.root || tree.value().root().sum != k.total || tree.value().depth() != k.depth) {
    return RoeErrorBase(what + "'s tree is not the one committed");
  }
  auto found = candidates(c, task, tree.value());
  if (!found) {
    return found.error();
  }
  std::string failed;
  for (challenge::Answer& a : found.value()) {
    failed = checkByChain(read, c, a, caller);
    if (failed.empty()) {
      return std::move(a);
    }
  }
  return RoeErrorBase("its answer fails the chain's check: " + failed);
}

Answers::Answers(ChainView& chain, uint64_t series, LedgerSigner signer, std::string genesisHash)
    : chain_(chain), series_(series), signer_(std::move(signer)), genesisHash_(std::move(genesisHash)) {}

Roe<uint64_t> Answers::bondOf() {
  if (bond_ != 0) {
    return bond_;
  }
  auto s = programAt(chain_, series_, BuiltIn::SERIES, "series");
  if (!s) {
    return s.error();
  }
  auto terms = series::Terms::decode(s.value().second.terms);
  if (!terms) {
    return RoeErrorBase("series " + std::to_string(series_) + ": " + terms.error().message);
  }
  bond_ = terms.value().bond;
  return bond_;
}

Roe<FollowStep> Answers::follow(const std::optional<Position>& at, size_t limit) {
  const Position from = at.value_or(Position{0, genesisHash_});
  auto bond = bondOf();
  if (!bond) {
    return bond.error();
  }
  if (bond.value() == 0) {
    return FollowStep{{}, from, {}};
  }
  return Follower(chain_, bond.value()).step(from, limit);
}

Roe<AnswersRead> Answers::read(const std::set<uint64_t>& open) {
  AnswersRead out;
  auto genesis = chain_.account(ledger::AccountIds::ID_GENESIS);
  if (!genesis) {
    return genesis.error();
  }
  auto rules = recordRulesOf(genesis.value());
  if (!rules) {
    return RoeErrorBase("the chain's config: " + rules.error().message);
  }
  out.rules = std::move(rules.value());
  out.network = networkOf(out.rules.configs.front());
  for (const auto& config : out.rules.configs) {
    const ledger::program::Network net = networkOf(config);
    if (net.paramsOf(BuiltIn::CHALLENGE) == nullptr) {
      continue; // no challenge opens under it
    }
    auto params = ledger::program::paramsOf<challenge::Params>(net, BuiltIn::CHALLENGE);
    if (!params) {
      return RoeErrorBase("the chain's challenge parameters: " + params.error().message);
    }
    const uint64_t slots =
        (params.value().answerWindowSeconds + net.slotDuration - 1) / std::max<uint64_t>(net.slotDuration, 1);
    out.answerWindowSlots = std::max(out.answerWindowSlots, slots);
  }

  auto s = programAt(chain_, series_, BuiltIn::SERIES, "series");
  if (!s) {
    return s.error();
  }
  auto seriesTerms = series::Terms::decode(s.value().second.terms);
  if (!seriesTerms) {
    return RoeErrorBase("series " + std::to_string(series_) + ": " + seriesTerms.error().message);
  }
  out.series = series_;
  out.seriesTerms = seriesTerms.value();
  out.seriesView = viewOf(s.value().first, s.value().second);
  out.bond = out.seriesTerms.bond;
  if (out.bond == 0) {
    return out;
  }
  auto b = programAt(chain_, out.bond, BuiltIn::BOND, "bond");
  if (!b) {
    return b.error();
  }
  auto bondTerms = bond::Terms::decode(b.value().second.terms);
  if (!bondTerms) {
    return RoeErrorBase("bond " + std::to_string(out.bond) + ": " + bondTerms.error().message);
  }
  out.bondTerms = bondTerms.value();
  out.bondView = viewOf(b.value().first, b.value().second);
  out.slot = b.value().first.slot;
  const auto& config = out.rules.configs.front();
  out.blockStartS = config.genesisTime + static_cast<int64_t>(out.slot * config.slotDuration);
  out.at = ReadAt{b.value().first.block, b.value().first.blockHash};

  for (const uint64_t id : open) {
    auto proven = chain_.account(id);
    if (!proven) {
      return proven.error();
    }
    auto account = programOf(proven.value());
    ChallengeRead c;
    c.account = id;
    c.proven = std::move(proven.value());
    if (c.proven.block > out.at.height) {
      out.at = ReadAt{c.proven.block, c.proven.blockHash};
    }
    if (!account || (account.value() && account.value()->program != BuiltIn::CHALLENGE)) {
      c.unreadable = "the account is not a challenge" + (account ? std::string() : ": " + account.error().message);
    } else if (account.value()) {
      auto terms = challenge::Terms::decode(account.value()->terms);
      if (terms) {
        c.terms = std::move(terms.value());
      } else {
        c.unreadable = "its terms don't read: " + terms.error().message;
      }
      c.status = challenge::statusOf(*account.value());
      c.program = std::move(account.value());
    }
    out.challenges.push_back(std::move(c));
  }
  return out;
}

AnswersPlan Answers::plan(const engine::Book& book, const AnswersRead& read) {
  AnswersPlan out;
  // The pending answers, by challenge.
  std::map<uint64_t, std::pair<uint64_t, const engine::RecordEffect*>> pending;
  for (const auto& [id, record] : book.pendingRecords()) {
    if (record.kind == RecordKind::Answer) {
      if (const auto challengeId = engine::numberOf(record.object)) {
        pending[*challengeId] = {id, &record};
      }
    }
  }
  for (const ChallengeRead& c : read.challenges) {
    if (book.challenges().count(c.account) == 0) {
      continue; // ended by an earlier read
    }
    const auto p = pending.find(c.account);
    if (!c.unreadable.empty()) {
      out.alarms.push_back({c.account, c.unreadable});
      continue;
    }
    if (!c.program || c.status != challenge::Status::Open || c.terms.bond != read.bond) {
      // Answered (by its answer or another's: the chain takes one), settled after a slash, or gone.
      out.ended.push_back(c.account);
      if (p != pending.end()) {
        const bool answered = c.program && c.status == challenge::Status::Answered;
        out.settle.push_back(Settle{p->second.first,
                                    answered ? SettledEffect::Outcome::Included : SettledEffect::Outcome::Dead,
                                    answered ? c.proven.block : 0});
      }
      continue;
    }
    const uint64_t deadline = c.terms.deadlineSlot;
    if (read.slot > deadline) {
      out.alarms.push_back({c.account, "unanswered past its deadline, slot " + std::to_string(deadline) +
                                           ": the bond can be slashed for it"});
      continue;
    }
    const uint64_t window = read.answerWindowSlots;
    const uint64_t opened = deadline > window ? deadline - window : 0;
    if (read.slot >= opened + window / 2) {
      out.alarms.push_back(
          {c.account, "unanswered at half its window: its deadline is slot " + std::to_string(deadline)});
    }
    if (p != pending.end()) {
      if (read.blockStartS > p->second.second->untilSec) {
        // Built again once it is journaled dead, which waits for this read to be final.
        out.settle.push_back(Settle{p->second.first, SettledEffect::Outcome::Dead, 0});
      }
      continue;
    }
    auto period = book.closedPeriod(c.terms.commitment.period);
    if (!period) {
      out.alarms.push_back({c.account, "period " + std::to_string(c.terms.commitment.period) +
                                           ", which it holds the bank to, is no longer kept"});
      continue;
    }
    AnswerTask task{c.account, period, {}};
    if (c.terms.opening.kind == challenge::Kind::Holds) {
      if (const engine::OwnedLeaf* leaf = leafByKey(*period, keysHeld(c.terms).back())) {
        for (const std::string& id : {leaf->ids().accountId, leaf->ids().payerId}) {
          const auto accountId = contract::AccountId::fromBytes(id);
          const engine::Account* account = accountId ? book.account(*accountId) : nullptr;
          if (account != nullptr) {
            task.keys.emplace(id, account->publicKey);
          }
        }
      }
    }
    out.answer.push_back(std::move(task));
  }
  return out;
}

AnswersBuilt Answers::build(const AnswersRead& read, const AnswersPlan& plan, int64_t nowS) const {
  AnswersBuilt out;
  for (const AnswerTask& task : plan.answer) {
    const auto c = std::find_if(read.challenges.begin(), read.challenges.end(),
                                [&](const ChallengeRead& r) { return r.account == task.challenge; });
    if (c == read.challenges.end()) {
      continue;
    }
    auto answer = answerOf(read, *c, task, signer_.account);
    if (!answer) {
      out.cannot.push_back({task.challenge, answer.error().message});
      continue;
    }
    auto built = buildRecord(read.rules, genesisHash_, signer_,
                             programs::answerCall(task.challenge, read.bondTerms.timelyPeriods, answer.value()), nowS);
    if (!built) {
      out.cannot.push_back({task.challenge, "its record: " + built.error().message});
      continue;
    }
    out.answers.push_back(AnswerBuilt{task.challenge, std::move(built.value())});
  }
  return out;
}

Roe<std::vector<engine::RecordEffect>> Answers::apply(engine::Bank& bank, const AnswersPlan& plan,
                                                      const AnswersBuilt& built) {
  for (const Settle& s : plan.settle) {
    if (bank.book().pendingRecords().count(s.id) == 0) {
      continue; // settled by an earlier read
    }
    if (auto settled = bank.recordSettled(s.id, s.outcome, s.height); !settled) {
      return RoeErrorBase("record " + std::to_string(s.id) + ": " + settled.error().message);
    }
  }
  for (const uint64_t id : plan.ended) {
    if (bank.book().challenges().count(id) == 0) {
      continue;
    }
    if (auto ended = bank.challengeEnded(id); !ended) {
      return RoeErrorBase("challenge " + std::to_string(id) + ": " + ended.error().message);
    }
  }
  for (const AnswerBuilt& answer : built.answers) {
    const std::string object = engine::objectOf(answer.challenge);
    if (bank.book().challenges().count(answer.challenge) == 0 ||
        bank.book().pendingRecords().count(engine::recordId(RecordKind::Answer, object)) != 0) {
      continue;
    }
    auto journaled = bank.recordBuilt(RecordKind::Answer, object, answer.record.bytes, answer.record.untilSec);
    if (!journaled) {
      return RoeErrorBase("challenge " + std::to_string(answer.challenge) + "'s answer: " + journaled.error().message);
    }
  }
  std::vector<engine::RecordEffect> toSend;
  for (const auto& [id, record] : bank.book().pendingRecords()) {
    if (record.kind == RecordKind::Answer) {
      toSend.push_back(record);
    }
  }
  return toSend;
}

std::vector<SendResult> Answers::send(const std::vector<engine::RecordEffect>& records) {
  std::vector<SendResult> out;
  for (const engine::RecordEffect& record : records) {
    out.push_back(chain_.send(record.bytes));
  }
  return out;
}

} // namespace pp::bank::chain
