// The answers (projects/ledger DESIGN § 2, "Answers, step by step") over a scripted chain and a real bank: the follower's
// challenges journaled; each kind answered from the closed period of the commitment it copied and checked by the
// chain's own `answer`; journaled before the first send and sent again as the same bytes; ended, dead and built again;
// and what the bank can't answer, or is running out of time on, raised.

#include "TestBank.h"
#include "TestChain.h"

#include "bank/chain/Anchor.h"
#include "bank/chain/Answers.h"
#include "bank/chain/programs/Challenge.h"
#include "bank/contract/Calls.h"
#include "bank/contract/Receipt.h"
#include "bank/engine/PeriodTree.h"

#include "crypto/MlDsa.h"
#include "ledger/ledger/AccountIds.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Owner.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>

using namespace pp;
using namespace pp::bank::chain;
using namespace pp::bank::chain::test_chain;
using namespace pp::bank::engine;
using namespace pp::bank::engine::test_bank;
namespace series = pp::ledger::program::series;
namespace vault = pp::ledger::program::vault;
namespace challenge = pp::ledger::program::challenge;
namespace bond = pp::ledger::program::bond;
using pp::bank::contract::DepositRefFields;
using pp::bank::contract::OpenFields;
using pp::bank::contract::TransferFields;

namespace {

const std::string AUDIENCE = "12D3KooWBank";
constexpr int64_t IN_0 = 50'000;
constexpr int64_t IN_1 = 150'000;
constexpr int64_t NOW_S = IN_1 / 1000;
/** The bond's proven slot: one a second from the genesis, the answer window 72 h. */
constexpr uint64_t SLOT = 150;
constexpr uint64_t WINDOW = 72 * 3600;
constexpr uint64_t CHALLENGE = 77;

LedgerSigner ledgerSigner() {
  auto pair = crypto::MlDsa::GenerateKeyPairFromSeed(crypto::ByteVector(32, 0x5c));
  EXPECT_TRUE(pair);
  return LedgerSigner{LEDGER_ACCOUNT, std::string(pair->public_key.begin(), pair->public_key.end()),
                      std::string(pair->secret_key.begin(), pair->secret_key.end())};
}

/** The test genesis, with the network's challenge parameters (a new network's defaults). */
ProvenAccount genesisWithChallenges() {
  ledger::GenesisAccountMeta meta;
  EXPECT_TRUE(meta.ltsFromString(genesisWith(1, 12).attachment));
  meta.config.programs.params.push_back({ledger::program::BuiltIn::CHALLENGE, challenge::Params{}.encode()});
  ProvenAccount account;
  account.wallet = ledger::Wallet{};
  account.attachment = meta.ltsToString();
  return account;
}

class AnswersTest : public ::testing::Test {
protected:
  TestChain chain{1};
  ScriptedView view{chain};
  Person receiptKey = person('\x55');
  Person alice = person('\x21');
  Person bob = person('\x22');
  std::filesystem::path path =
      std::filesystem::temp_directory_path() /
      (std::string("pp_bank_answers_") + ::testing::UnitTest::GetInstance()->current_test_info()->name() + ".sqlite");
  std::unique_ptr<Bank> bank;
  Answers answers{view, SERIES, ledgerSigner(), chain.at(0).hash};
  series::Terms terms = seriesTerms(VAULT);

  struct Step {
    AnswersPlan plan;
    AnswersBuilt built;
    std::vector<std::string> sent;
  };

  void SetUp() override {
    removeFiles();
    terms.domain = std::string(pp::bank::contract::STATEMENT_DOMAIN);
    view.state.finalized = 1000;
    view.accounts[ledger::AccountIds::ID_GENESIS] = genesisWithChallenges();
    bondAt(SLOT);
    view.accounts[SERIES] = seriesWith(terms, 1, {}, SLOT);
    auto journal = Journal::open(path.string());
    ASSERT_TRUE(journal);
    BankConfig config;
    config.audience = AUDIENCE;
    config.receiptPublicKey = receiptKey.publicKey;
    config.receiptSecretKey = receiptKey.secretKey;
    config.network = "testnet";
    auto opened = Bank::open(config, makeBook(SERIES, true), std::move(journal.value()));
    ASSERT_TRUE(opened) << opened.error().message;
    bank = std::move(opened.value());
    for (const Person* who : {&alice, &bob}) {
      ASSERT_EQ(send(*who, OpenFields{std::string(1, '\x01') + who->publicKey, filled('\x31'), ""}).status, 200);
    }
    ASSERT_EQ(send(alice, DepositRefFields{filled('\x61')}).status, 200);
    const std::string ref = ledger::program::owned::depositReference(alice.id.bytes(), filled('\x61'));
    // Alice's 700 credited in period 0, and 100 of it to Bob (a fee of 2).
    ASSERT_TRUE(bank->depositSeen(SeenDeposit{0, 900, 10, ref, 700}, IN_0));
    const OwnedLeaf leaf = bank->book().account(alice.id)->leaf;
    ASSERT_EQ(send(alice, TransferFields{"t", bob.id, 100, filled('\x62'),
                                         authorize(alice, leaf, 102,
                                                   ledger::program::owned::creditPurposeToClaim(bob.id.bytes(), 100,
                                                                                                filled('\x62')))})
                  .status,
              200);
    ASSERT_TRUE(bank->closePeriod(bank->book().depositsFrom(), 120, IN_1));
  }
  void TearDown() override {
    bank.reset();
    removeFiles();
  }
  void removeFiles() {
    for (const char* suffix : {"", "-wal", "-shm"}) {
      std::filesystem::remove(path.string() + suffix);
    }
  }
  Answer send(const Person& who, pp::bank::contract::CallFields fields) {
    SignedCall c{AUDIENCE, who.id, std::move(fields), IN_0};
    EXPECT_TRUE(c.sign(who.secretKey));
    return bank->handle(pp::bank::contract::nameOf(c.call()), c.toJson(), IN_0);
  }
  void bondAt(uint64_t slot) {
    ProvenAccount b = bondWith(50'000);
    b.block = slot;
    b.slot = slot;
    view.accounts[BOND] = b;
  }
  const ClosedPeriod& periodZero() { return *bank->book().closedPeriod(0); }
  /** Period 0 as the series kept it: the bank's tree, unless the test says otherwise. */
  series::Kept keptZero() {
    auto tree = periodTree(periodZero());
    EXPECT_TRUE(tree) << tree.error().message;
    return series::Kept{0, tree->root().hash, tree->root().sum, tree->depth(), periodZero().lastSequence, 1, 140, 140};
  }
  const OwnedLeaf& leafOf(const Person& who) {
    for (const OwnedLeaf& leaf : periodZero().leaves) {
      if (leaf.ids().accountId == who.id.bytes()) {
        return leaf;
      }
    }
    ADD_FAILURE() << "no leaf";
    return periodZero().leaves.front();
  }
  /** Challenge `id` of the bank's bond, opened on `opening`, as proven; the book follows it. */
  void challenged(const challenge::Opening& opening, challenge::Status status = challenge::Status::Open,
                  std::optional<series::Kept> kept = {}, uint64_t deadline = SLOT + WINDOW - 10,
                  uint64_t id = CHALLENGE) {
    challenge::Terms t;
    t.bond = BOND;
    t.challenger = 555;
    t.opening = opening;
    t.commitment = kept.value_or(keptZero());
    t.statementPeriod = 0;
    t.deadlineSlot = deadline;
    ledger::ProgramAccount account;
    account.program = ledger::program::BuiltIn::CHALLENGE;
    account.terms = t.encode();
    account.capacity = challenge::capacityNeeded();
    account.storage["state"] = std::string(1, static_cast<char>(status));
    ProvenAccount proven;
    proven.block = SLOT;
    proven.slot = SLOT;
    proven.wallet = fundedWallet(100);
    proven.attachment = account.ltsToString();
    view.accounts[id] = proven;
    if (bank->book().challenges().count(id) == 0) {
      const uint64_t at = bank->book().followed() ? bank->book().followed()->first + 1 : 1;
      ASSERT_TRUE(bank->followed(at, std::string(32, static_cast<char>(at)), {id}));
    }
  }
  challenge::Opening included(size_t statement = 0) {
    challenge::Opening o;
    o.kind = challenge::Kind::Included;
    o.statement.domain = std::string(pp::bank::contract::STATEMENT_DOMAIN);
    o.statement.sequence = periodZero().statements.at(statement).sequence;
    o.statement.contentHash = periodZero().statements.at(statement).contentHash;
    return o;
  }
  Step step(int64_t nowS = NOW_S) {
    Step out;
    auto read = answers.read(bank->book().challenges());
    EXPECT_TRUE(read) << read.error().message;
    if (!read) {
      return out;
    }
    out.plan = Answers::plan(bank->book(), read.value());
    out.built = answers.build(read.value(), out.plan, nowS);
    auto toSend = Answers::apply(*bank, out.plan, out.built);
    EXPECT_TRUE(toSend) << toSend.error().message;
    for (const auto& record : toSend.value()) {
      out.sent.push_back(record.bytes);
    }
    answers.send(toSend.value());
    return out;
  }
  std::optional<Position> followed() {
    const auto& at = bank->book().followed();
    return at ? std::optional<Position>(Position{at->first, at->second}) : std::nullopt;
  }
  /**
   * Alice's leaf after `call` in period 1, then periods 1 to 3 closed with nothing more: period 0's statement of 700
   * challenged with period 3 as the target, two periods after her old leaf's last change; the answer sent.
   */
  void heldTwoPeriodsOn(pp::bank::contract::CallFields fields) {
    const OwnedLeaf atZero = leafOf(alice);
    SignedCall c{AUDIENCE, alice.id, std::move(fields), IN_1};
    ASSERT_TRUE(c.sign(alice.secretKey));
    const auto done = bank->handle(pp::bank::contract::nameOf(c.call()), c.toJson(), IN_1);
    ASSERT_EQ(done.status, 200) << done.json;
    constexpr int64_t PERIOD = 100'000; // ms
    for (uint64_t p = 1; p <= 3; ++p) {
      ASSERT_TRUE(
          bank->closePeriod(bank->book().depositsFrom(), 120 + 100 * p, IN_1 + static_cast<int64_t>(p) * PERIOD));
    }
    const ClosedPeriod& three = *bank->book().closedPeriod(3);
    auto tree = periodTree(three);
    ASSERT_TRUE(tree) << tree.error().message;
    const series::Kept kept{3, tree->root().hash, tree->root().sum, tree->depth(), three.lastSequence, 1, 440, 440};

    challenge::Opening o;
    o.kind = challenge::Kind::Holds;
    o.statement = included().statement;
    o.key = atZero.key();
    o.amount = 700;
    o.debited = 0;
    o.lastAuth = ledger::program::owned::zeros();
    o.other = filled('\x01');
    o.statement.contentHash = ledger::program::Leaf::leafStatementHash(o.key, o.amount, o.debited, o.lastAuth, o.other);
    // Held along the leaf's chain from the state the statement found it in.
    o.target = challenge::Opening::Target{3, atZero.state(), atZero.ids()};
    ASSERT_NO_FATAL_FAILURE(challenged(o, challenge::Status::Open, kept));

    const auto keys = ledger::program::owned::chainKeys(atZero.ids(), atZero.state(), 4);
    ASSERT_EQ(keys.size(), 4u);
    EXPECT_NE(keys.back(), atZero.key()) << "the chain moved on";
    const auto it = std::find_if(three.leaves.begin(), three.leaves.end(),
                                 [&](const OwnedLeaf& leaf) { return leaf.key() == keys.back(); });
    ASSERT_NE(it, three.leaves.end()) << "the old leaf is in period 3's tree under that period's chain key";
    EXPECT_EQ(it->amount(), 0u);

    auto s = step();
    EXPECT_EQ(cannot(s), "");
    ASSERT_EQ(s.sent.size(), 1u);
    auto answer = programs::answerIn(s.sent.front());
    ASSERT_TRUE(answer);
    EXPECT_EQ(answer->form, challenge::Answer::Form::Owned);
    EXPECT_EQ(answer->amount, 0u);
    EXPECT_EQ(answer->debited, 700u);
    EXPECT_TRUE(answer->owner) << "lowered since the statement: the owner's say";
  }
  /** Alice's leaf as period 1 holds it: the chain's next key. */
  OwnedLeaf aliceInOne() {
    OwnedLeaf live = bank->book().account(alice.id)->leaf;
    live.bringTo(1);
    return live;
  }
  static std::string cannot(const Step& s) {
    if (!s.built.cannot.empty()) {
      return s.built.cannot.front().why;
    }
    return s.plan.alarms.empty() ? "" : "alarm: " + s.plan.alarms.front().why;
  }
};

TEST_F(AnswersTest, TheFollowerPicksOutTheBondsChallengesFromBlockZero) {
  chain.grow(3, {programCall(555, BOND, bond::M_CHALLENGE, {CHALLENGE})});
  view.state.tip = view.state.finalized = 3;
  auto first = answers.follow(followed());
  ASSERT_TRUE(first) << first.error().message;
  EXPECT_EQ(first->to.height, 3u);
  EXPECT_EQ(first->challenges, std::vector<uint64_t>{CHALLENGE});
  ASSERT_TRUE(bank->followed(first->to.height, first->to.hash, first->challenges));
  EXPECT_EQ(bank->book().challenges(), std::set<uint64_t>{CHALLENGE});

  auto again = answers.follow(followed());
  ASSERT_TRUE(again);
  EXPECT_EQ(again->to.height, 3u) << "nothing final past it";
  EXPECT_TRUE(again->challenges.empty());
}

TEST_F(AnswersTest, AnIncludedStatementIsAnsweredByItsLeafsPathThenSentAgainAsTheSameBytes) {
  ASSERT_NO_FATAL_FAILURE(challenged(included()));
  auto first = step();
  EXPECT_EQ(cannot(first), "");
  ASSERT_EQ(first.sent.size(), 1u);
  auto answer = programs::answerIn(first.sent.front());
  ASSERT_TRUE(answer) << answer.error().message;
  EXPECT_EQ(answer->form, challenge::Answer::Form::Path);
  EXPECT_EQ(bank->book().pendingRecords().size(), 1u);

  auto second = step();
  EXPECT_TRUE(second.built.answers.empty()) << "one pending is not built again";
  EXPECT_EQ(second.sent, first.sent);
}

TEST_F(AnswersTest, ADepositIsAnsweredByThePayeesLeafAndTheCreditsPath) {
  challenge::Opening o;
  o.kind = challenge::Kind::Deposit;
  o.amount = 700;
  o.deposit = challenge::Opening::DepositCredit{VAULT, 0, alice.id.bytes(), filled('\x61'), {}};
  ASSERT_NO_FATAL_FAILURE(challenged(o));
  auto s = step();
  EXPECT_EQ(cannot(s), "");
  ASSERT_EQ(s.sent.size(), 1u);
  auto answer = programs::answerIn(s.sent.front());
  ASSERT_TRUE(answer);
  EXPECT_EQ(answer->form, challenge::Answer::Form::Credited);
  EXPECT_EQ(answer->creditAmount, 700u);
}

TEST_F(AnswersTest, AHoldsOfALeafLoweredSinceCarriesItsOwnersSay) {
  // The deposit's statement said 700, nothing debited; the transfer lowered it by 102 since.
  const OwnedLeaf& leaf = leafOf(alice);
  challenge::Opening o;
  o.kind = challenge::Kind::Holds;
  o.statement = included().statement;
  o.key = leaf.key();
  o.amount = 700;
  o.debited = 0;
  o.lastAuth = ledger::program::owned::zeros();
  o.other = filled('\x01');
  o.statement.contentHash = ledger::program::Leaf::leafStatementHash(o.key, o.amount, o.debited, o.lastAuth, o.other);
  ASSERT_NO_FATAL_FAILURE(challenged(o));
  auto s = step();
  EXPECT_EQ(cannot(s), "");
  ASSERT_EQ(s.sent.size(), 1u);
  auto answer = programs::answerIn(s.sent.front());
  ASSERT_TRUE(answer);
  EXPECT_EQ(answer->form, challenge::Answer::Form::Owned);
  EXPECT_EQ(answer->amount, 598u);
  EXPECT_EQ(answer->debited, 102u);
  ASSERT_TRUE(answer->owner);
  EXPECT_EQ(answer->owner->publicKey, alice.publicKey);
}

TEST_F(AnswersTest, AHoldsOfALeafEmptiedSinceIsAnsweredUnderTheTargetsChainKey) {
  // All she has left to Bob: her leaf at 0, kept in the trees at its chain's key.
  const OwnedLeaf live = aliceInOne();
  ASSERT_NO_FATAL_FAILURE(heldTwoPeriodsOn(TransferFields{
      "t2", bob.id, 596, filled('\x63'),
      authorize(alice, live, 598, ledger::program::owned::creditPurposeToClaim(bob.id.bytes(), 596, filled('\x63')))}));
}

TEST_F(AnswersTest, AHoldsOfALeafMovedAwayFromIsAnsweredUnderTheTargetsChainKey) {
  // Her whole leaf to a fresh state: the old one retired at 0, kept in the trees at its chain's key.
  const OwnedLeaf live = aliceInOne();
  ASSERT_NO_FATAL_FAILURE(heldTwoPeriodsOn(pp::bank::contract::MoveFields{
      "mv", filled('\x3a'), live.amount() - 1, filled('\x73'),
      authorize(alice, live, live.amount(),
                ledger::program::owned::creditPurposeToClaim(alice.id.bytes(), live.amount() - 1, filled('\x73')))}));
}

TEST_F(AnswersTest, WhatTheBankCantAnswerIsRaisedNotSent) {
  challenge::Opening forged = included();
  forged.statement.contentHash = filled('\x7f');
  ASSERT_NO_FATAL_FAILURE(challenged(forged));
  auto s = step();
  EXPECT_EQ(cannot(s), "statement " + std::to_string(forged.statement.sequence) + " is not the bank's in period 0");
  EXPECT_TRUE(s.sent.empty());
  EXPECT_TRUE(bank->book().pendingRecords().empty());

  series::Kept other = keptZero();
  other.root = filled('\x7e');
  ASSERT_NO_FATAL_FAILURE(challenged(included(), challenge::Status::Open, other));
  EXPECT_EQ(cannot(step()), "period 0's tree is not the one committed");

  challenge::Opening service;
  service.kind = challenge::Kind::Holds;
  service.statement = included().statement;
  service.key = std::string(1, '\x80') + filled('\x01');
  service.lastAuth = ledger::program::owned::zeros();
  service.other = filled('\x01');
  service.statement.contentHash =
      ledger::program::Leaf::leafStatementHash(service.key, 0, 0, service.lastAuth, service.other);
  ASSERT_NO_FATAL_FAILURE(challenged(service));
  EXPECT_EQ(cannot(step()), "it holds the bank to a service's own leaf, and the bank keeps none");
}

TEST_F(AnswersTest, AnEndedChallengeEndsAndItsAnswerSettles) {
  ASSERT_NO_FATAL_FAILURE(challenged(included()));
  ASSERT_EQ(step().sent.size(), 1u);
  ASSERT_NO_FATAL_FAILURE(challenged(included(), challenge::Status::Answered));
  auto s = step();
  EXPECT_EQ(s.plan.ended, std::vector<uint64_t>{CHALLENGE});
  ASSERT_EQ(s.plan.settle.size(), 1u);
  EXPECT_EQ(s.plan.settle.front().outcome, SettledEffect::Outcome::Included);
  EXPECT_TRUE(s.sent.empty());
  EXPECT_TRUE(bank->book().challenges().empty());
  EXPECT_TRUE(bank->book().pendingRecords().empty());
}

TEST_F(AnswersTest, AnAnswerDeadPastItsWindowIsBuiltAgain) {
  ASSERT_NO_FATAL_FAILURE(challenged(included()));
  const auto first = step();
  ASSERT_EQ(first.sent.size(), 1u);
  // Proven at a block past its window, the challenge still open: dead, then built again.
  bondAt(SLOT + 10'000);
  auto dead = step(NOW_S + 10'000);
  ASSERT_EQ(dead.plan.settle.size(), 1u);
  EXPECT_EQ(dead.plan.settle.front().outcome, SettledEffect::Outcome::Dead);
  auto again = step(NOW_S + 10'000);
  ASSERT_EQ(again.sent.size(), 1u);
  EXPECT_NE(again.sent, first.sent);
}

TEST_F(AnswersTest, OneRunningOutOfTimeIsRaised) {
  // Opened at SLOT - 10, proven half a window on.
  const uint64_t deadline = SLOT - 10 + WINDOW;
  const uint64_t now = SLOT + WINDOW / 2;
  bondAt(now);
  ASSERT_NO_FATAL_FAILURE(challenged(included(), challenge::Status::Open, {}, deadline));
  auto half = step(static_cast<int64_t>(now));
  ASSERT_EQ(half.plan.alarms.size(), 1u);
  EXPECT_EQ(half.plan.alarms.front().why,
            "unanswered at half its window: its deadline is slot " + std::to_string(deadline));
  EXPECT_EQ(half.sent.size(), 1u) << "still answered";

  ASSERT_NO_FATAL_FAILURE(challenged(included(1), challenge::Status::Open, {}, now - 1, CHALLENGE + 1));
  auto late = step(static_cast<int64_t>(now));
  ASSERT_EQ(late.plan.alarms.size(), 2u);
  EXPECT_EQ(late.plan.alarms.back().why,
            "unanswered past its deadline, slot " + std::to_string(now - 1) + ": the bond can be slashed for it");
  EXPECT_EQ(late.sent.size(), 1u) << "the late one is not answered";
}

TEST_F(AnswersTest, AChallengeWhoseTermsDontReadIsRaisedAndTheOthersAnswered) {
  ASSERT_NO_FATAL_FAILURE(challenged(included()));
  ProvenAccount broken = view.accounts.at(CHALLENGE);
  ledger::ProgramAccount account;
  ASSERT_TRUE(account.ltsFromString(broken.attachment));
  account.terms = "not terms";
  broken.attachment = account.ltsToString();
  view.accounts[CHALLENGE + 1] = broken;
  ASSERT_TRUE(bank->followed(9, filled('\x09'), {CHALLENGE + 1}));
  auto s = step();
  ASSERT_EQ(s.plan.alarms.size(), 1u);
  EXPECT_EQ(s.plan.alarms.front().challenge, CHALLENGE + 1);
  EXPECT_EQ(s.sent.size(), 1u);
}

} // namespace
