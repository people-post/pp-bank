// The anchor (projects/ledger DESIGN § 2, "The anchor, step by step") over a scripted chain and a real bank: a closed
// period's tree committed, journaled before the first send and sent again as the same bytes; settled by the series
// with the bank's root, a stop with another; dead past its window and built again; a late one paying its fee; and
// what it waits for or stops on.

#include "TestBank.h"
#include "TestChain.h"

#include "bank/chain/Anchor.h"
#include "bank/contract/Calls.h"
#include "bank/contract/Encoding.h"
#include "bank/engine/PeriodTree.h"

#include "common/ValueJson.h"
#include "crypto/MlDsa.h"
#include "ledger/ledger/AccountIds.h"
#include "ledger/program/Bond.h"
#include "ledger/program/Owner.h"
#include "ledger/program/Tree.h"

#include <gtest/gtest.h>

#include <filesystem>

using namespace pp;
using namespace pp::bank::chain;
using namespace pp::bank::chain::test_chain;
using namespace pp::bank::engine;
using namespace pp::bank::engine::test_bank;
namespace bond = pp::ledger::program::bond;
namespace series = pp::ledger::program::series;
namespace vault = pp::ledger::program::vault;
using pp::bank::contract::DepositRefFields;
using pp::bank::contract::OpenFields;

namespace {

const std::string AUDIENCE = "12D3KooWBank";
constexpr uint64_t BOND_HELD = 50'000;
constexpr int64_t IN_0 = 50'000;
constexpr int64_t IN_1 = 150'000;
constexpr int64_t NOW_S = IN_1 / 1000;

LedgerSigner ledgerSigner() {
  auto pair = crypto::MlDsa::GenerateKeyPairFromSeed(crypto::ByteVector(32, 0x5c));
  EXPECT_TRUE(pair);
  return LedgerSigner{1'000'123, std::string(pair->public_key.begin(), pair->public_key.end()),
                      std::string(pair->secret_key.begin(), pair->secret_key.end())};
}

class AnchorTest : public ::testing::Test {
protected:
  TestChain chain{1};
  ScriptedView view{chain};
  Person receiptKey = person('\x55');
  Person alice = person('\x21');
  std::filesystem::path path =
      std::filesystem::temp_directory_path() /
      (std::string("pp_bank_anchor_") + ::testing::UnitTest::GetInstance()->current_test_info()->name() + ".sqlite");
  std::unique_ptr<Bank> bank;
  Anchor anchor{view, SERIES, ledgerSigner(), std::string(32, '\x01')};
  series::Terms terms = seriesTerms(VAULT);

  struct Step {
    AnchorPlan plan;
    AnchorBuilt built;
    std::vector<std::string> sent;
  };

  void SetUp() override {
    removeFiles();
    view.state.finalized = 1000;
    view.chainConfig = chainWith(1, 12);
    view.accounts[BOND] = bondWith(BOND_HELD);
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
    ASSERT_EQ(send(alice, OpenFields{std::string(1, '\x01') + alice.publicKey, filled('\x31'), ""}).status, 200);
    ASSERT_EQ(send(alice, DepositRefFields{filled('\x61')}).status, 200);
    const std::string ref = ledger::program::owned::depositReference(alice.id.bytes(), filled('\x61'));
    // Alice's 700 credited in period 0.
    ASSERT_TRUE(bank->depositSeen(SeenDeposit{0, 900, 10, ref, 700}, IN_0));
    vaultHolds(1000);
    seriesAt(0, {}, 140);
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
  void vaultHolds(uint64_t held, std::vector<vault::Deposit> deposits = {}) {
    deposits.insert(deposits.begin(), vault::Deposit{900, 700, 0, 10, std::string(32, 'r')});
    view.accounts[VAULT] = vaultWith(deposits, 140, 16, held);
  }
  void seriesAt(uint64_t next, const std::vector<series::Kept>& kept, uint64_t slot) {
    view.accounts[SERIES] = seriesWith(terms, next, kept, slot);
  }
  void closeZero() { ASSERT_TRUE(bank->closePeriod(bank->book().depositsFrom(), 120, IN_1)); }
  Step step(int64_t nowS = NOW_S) {
    Step out;
    auto read = anchor.read();
    EXPECT_TRUE(read) << read.error().message;
    if (!read) {
      return out;
    }
    out.plan = Anchor::plan(bank->book(), read.value());
    auto built = anchor.build(read.value(), out.plan, nowS);
    EXPECT_TRUE(built) << built.error().message;
    out.built = built.value();
    auto toSend = Anchor::apply(*bank, out.plan, out.built);
    EXPECT_TRUE(toSend) << toSend.error().message;
    for (const auto& record : toSend.value()) {
      out.sent.push_back(record.bytes);
    }
    anchor.send(toSend.value());
    return out;
  }
  series::Kept keptFor(const programs::Commitment& c, uint64_t height) {
    return series::Kept{c.period, c.root, c.total, c.depth, c.lastSequence, c.deposits, height, height};
  }
};

TEST_F(AnchorTest, AClosedPeriodIsCommittedJournaledThenSentAgainAsTheSameBytes) {
  auto open = step();
  EXPECT_EQ(open.plan.waits, "period 0 has not closed");
  EXPECT_TRUE(open.sent.empty());

  ASSERT_NO_FATAL_FAILURE(closeZero());
  auto first = step();
  ASSERT_TRUE(first.plan.stop.empty()) << first.plan.stop;
  ASSERT_TRUE(first.built.commitment);
  const programs::Commitment c = *first.built.commitment;
  EXPECT_EQ(c.period, 0u);
  EXPECT_EQ(c.total, 700u) << "alice's 700, the bank's leaf empty";
  EXPECT_EQ(c.deposits, 1u);
  EXPECT_FALSE(c.final);
  EXPECT_EQ(first.built.pay, 0u) << "its window ends long before the deadline";
  // The root is the tree over the period's leaves as the book took them at its close.
  const auto period = bank->book().closedPeriod(0);
  ASSERT_NE(period, nullptr);
  // A statement leaf for each receipt statement of the period, then the balance leaves (FORMATS § 6).
  std::vector<ledger::program::Leaf> leaves;
  ASSERT_FALSE(period->statements.empty());
  for (const auto& s : period->statements) {
    leaves.push_back({ledger::program::Leaf::statementKey("pp-bank:balance", s.sequence), s.contentHash, 0});
  }
  std::sort(leaves.begin(), leaves.end(), [](const auto& a, const auto& b) { return a.key < b.key; });
  const auto built = statementLeaves(*period);
  ASSERT_EQ(built.size(), leaves.size());
  for (size_t i = 0; i < leaves.size(); ++i) {
    EXPECT_EQ(built[i].key, leaves[i].key);
    EXPECT_EQ(built[i].contentHash, leaves[i].contentHash);
    EXPECT_EQ(built[i].amount, 0u);
  }
  for (const OwnedLeaf& leaf : period->leaves) {
    leaves.push_back({leaf.key(), leaf.contentHash(), leaf.amount()});
  }
  auto tree = ledger::program::Tree::build(leaves);
  ASSERT_TRUE(tree) << tree.error().message;
  EXPECT_EQ(c.root, tree.value().root().hash);
  EXPECT_EQ(c.total, 700u) << "statement leaves hold nothing";
  EXPECT_EQ(c.depth, tree.value().depth());
  // The last statement signed, its sequence `seq · 16 + i`: Alice's deposit credit, one leg.
  EXPECT_EQ(c.lastSequence, period->lastSequence);
  EXPECT_EQ(period->lastSequence, bank->book().headSeq() * 16);
  EXPECT_EQ(period->statements.back().sequence, period->lastSequence);

  ASSERT_EQ(first.sent.size(), 1u);
  EXPECT_EQ(programs::commitmentIn(first.sent[0]).value(), c);
  ASSERT_EQ(bank->book().pendingRecords().size(), 1u) << "journaled";
  EXPECT_EQ(bank->book().pendingRecords().begin()->second.id, recordId(RecordKind::Commit, objectOf(0)));

  // Not in a block yet: the same bytes again, nothing built.
  auto again = step(NOW_S + 30);
  EXPECT_FALSE(again.built.commitment);
  EXPECT_EQ(again.sent, first.sent);
  EXPECT_EQ(view.sent.size(), 2u);
}

TEST_F(AnchorTest, InABlockWithTheBanksRootItSettles) {
  ASSERT_NO_FATAL_FAILURE(closeZero());
  const auto first = step();
  ASSERT_TRUE(first.built.commitment);
  seriesAt(1, {keptFor(*first.built.commitment, 160)}, 170);
  const auto settled = step();
  ASSERT_EQ(settled.plan.settle.size(), 1u);
  EXPECT_EQ(settled.plan.settle[0].outcome, SettledEffect::Outcome::Included);
  EXPECT_EQ(settled.plan.settle[0].height, 160u);
  EXPECT_TRUE(bank->book().pendingRecords().empty());
  EXPECT_EQ(settled.plan.waits, "period 1 has not closed");
  EXPECT_TRUE(settled.sent.empty());
}

TEST_F(AnchorTest, AnchorsListTheCommitmentsInAFinalBlock) {
  const auto anchors = [&] {
    const auto answer = bank->handle("anchors", "{}", IN_1);
    EXPECT_EQ(answer.status, 200);
    return common::ParseObject(answer.json).value().getArray("anchors")->elements;
  };
  ASSERT_NO_FATAL_FAILURE(closeZero());
  const auto first = step();
  ASSERT_TRUE(first.built.commitment);
  EXPECT_TRUE(anchors().empty()) << "sent, not in a block yet";

  seriesAt(1, {keptFor(*first.built.commitment, 160)}, 170);
  step();
  const auto listed = anchors();
  ASSERT_EQ(listed.size(), 1u);
  const common::Object& a = *std::get<std::shared_ptr<common::Object>>(listed[0]);
  EXPECT_EQ(a.getString("period"), "0");
  EXPECT_EQ(pp::bank::contract::fromBase64Url(*a.getString("root")), first.built.commitment->root);
  EXPECT_EQ(a.getString("total"), "700");
  EXPECT_EQ(a.getString("depth"), std::to_string(first.built.commitment->depth));
  EXPECT_EQ(a.getString("last_sequence"), std::to_string(first.built.commitment->lastSequence));
  EXPECT_EQ(a.getString("deposits"), "1");
  EXPECT_EQ(a.getIf<bool>("final"), false);
}

TEST_F(AnchorTest, AProofOfAPeriodNoLongerKeptIsRefused) {
  using pp::bank::contract::ProofFields;
  // Periods 0 to 16 closed: past the series' 16 kept, period 0 is too old, whatever the request.
  for (int64_t p = 0; p <= 16; ++p) {
    ASSERT_TRUE(
        bank->closePeriod(bank->book().depositsFrom(), static_cast<uint64_t>(120 + 100 * p), IN_1 + p * 100'000));
  }
  const auto old = send(alice, ProofFields{0});
  EXPECT_EQ(old.status, 400) << old.json;
  EXPECT_NE(old.json.find("invalid_request"), std::string::npos) << old.json;
  EXPECT_EQ(send(alice, ProofFields{1}).status, 503) << "kept, not committed yet";
}

TEST_F(AnchorTest, AnAccountsProofOfACommittedPeriodRebuildsToItsRoot) {
  using pp::bank::contract::fromBase64Url;
  using pp::bank::contract::ProofFields;
  ASSERT_NO_FATAL_FAILURE(closeZero());
  const auto first = step();
  ASSERT_TRUE(first.built.commitment);
  const programs::Commitment c = *first.built.commitment;
  const auto busy = send(alice, ProofFields{0});
  EXPECT_EQ(busy.status, 503) << "sent, not in a block yet";

  seriesAt(1, {keptFor(c, 160)}, 170);
  step();
  const auto answer = send(alice, ProofFields{0});
  ASSERT_EQ(answer.status, 200) << answer.json;
  const auto body = common::ParseObject(answer.json).value();
  const auto commitment = *body.getObject("commitment");
  EXPECT_EQ(fromBase64Url(*commitment.getString("root")), c.root);
  EXPECT_EQ(commitment.getString("total"), "700");
  EXPECT_EQ(commitment.getString("last_sequence"), std::to_string(c.lastSequence));
  EXPECT_EQ(commitment.getString("deposits"), "1");

  // The app's check (FORMATS § 6): the leaf rebuilt from what it is given, its path reaching the committed root.
  const auto& leaves = body.getArray("leaves")->elements;
  ASSERT_EQ(leaves.size(), 1u) << "alice's own leaf; she is party to no hold";
  const common::Object& l = *std::get<std::shared_ptr<common::Object>>(leaves[0]);
  std::vector<std::pair<std::string, uint64_t>> credits;
  for (const auto& v : l.getArray("credits")->elements) {
    const common::Object& credit = *std::get<std::shared_ptr<common::Object>>(v);
    credits.emplace_back(*fromBase64Url(*credit.getString("id")), std::stoull(*credit.getString("amount")));
  }
  auto list = ledger::program::owned::creditList(credits);
  ASSERT_TRUE(list);
  const uint64_t amount = std::stoull(*l.getString("amount"));
  const ledger::program::Leaf leaf{
      *fromBase64Url(*l.getString("key")),
      ledger::program::owned::contentHash(
          std::stoull(*l.getString("debited")), *fromBase64Url(*l.getString("last_auth")),
          std::stoull(*l.getString("credited_before")), list->root().hash, *fromBase64Url(*l.getString("content"))),
      amount};
  ledger::program::owned::Ids ids;
  ids.accountId = alice.id.bytes();
  EXPECT_EQ(leaf.key, ids.keyFor(*fromBase64Url(*l.getString("salt"))));
  auto proofPath = ledger::program::Path::decode(*fromBase64Url(*l.getString("path")));
  ASSERT_TRUE(proofPath);
  auto root = proofPath->rootFrom(leaf);
  ASSERT_TRUE(root);
  EXPECT_EQ(root->hash, c.root);
  EXPECT_EQ(root->sum, c.total);

  EXPECT_EQ(send(alice, ProofFields{1}).status, 503) << "not committed yet";
}

TEST_F(AnchorTest, TheClosingPeriodsCommitmentIsTheFinalOne) {
  ASSERT_TRUE(bank->closing(0, IN_0));
  ASSERT_NO_FATAL_FAILURE(closeZero());
  const auto first = step();
  ASSERT_TRUE(first.built.commitment) << first.plan.waits << first.plan.stop;
  EXPECT_TRUE(first.built.commitment->final);
  EXPECT_TRUE(first.plan.final);
}

// Once the series ended, the close releases the bond: the anchor has nothing more to do, and a bond no longer open is
// no read error (the close's step comes after the anchor's in each of the link's steps). Before that it is the
// anchor's own stop.
TEST_F(AnchorTest, ABondNoLongerOpenIsTheCloseOnceTheSeriesEndedTheAnchorsStopBefore) {
  ledger::ProgramAccount account;
  ProvenAccount bond = view.accounts[BOND];
  ASSERT_TRUE(account.ltsFromString(bond.attachment));
  bond::State released;
  released.status = bond::Status::Released;
  account.storage["state"] = released.encode();
  bond.attachment = account.ltsToString();
  view.accounts[BOND] = bond;

  // Before the final commitment (slashed, or released early): the anchor's own stop, the same every read, not a failed
  // read tried again without end; its plan stops with it.
  auto read = anchor.read();
  ASSERT_TRUE(read) << read.error().message;
  EXPECT_NE(read.value().stop.find("is not open before the series' final commitment"), std::string::npos)
      << read.value().stop;
  EXPECT_EQ(Anchor::plan(bank->book(), read.value()).stop, read.value().stop);
  EXPECT_FALSE(Anchor::plan(bank->book(), read.value()).everyPiece) << "the anchor's own doubt";

  view.accounts[SERIES] =
      seriesWith(terms, 1, {series::Kept{0, std::string(32, 'r'), 0, 0, 0, 0, 140, 140}}, 140, true);
  read = anchor.read();
  ASSERT_TRUE(read) << read.error().message;
  EXPECT_TRUE(read.value().stop.empty()) << read.value().stop;
  const AnchorPlan plan = Anchor::plan(bank->book(), read.value());
  EXPECT_TRUE(plan.stop.empty()) << plan.stop;
  auto built = anchor.build(read.value(), plan, NOW_S);
  ASSERT_TRUE(built) << built.error().message;
  EXPECT_FALSE(built.value().commitment);
}

TEST_F(AnchorTest, AnotherRootThanTheBanksIsAStop) {
  ASSERT_NO_FATAL_FAILURE(closeZero());
  const auto first = step();
  ASSERT_TRUE(first.built.commitment);
  programs::Commitment other = *first.built.commitment;
  other.root = std::string(32, '\x7e');
  seriesAt(1, {keptFor(other, 160)}, 170);
  const auto stopped = step();
  EXPECT_EQ(stopped.plan.stop, "period 0 was committed with another root than the bank's");
  EXPECT_TRUE(stopped.plan.everyPiece) << "a doubt about the bank's ledger key";
  EXPECT_EQ(bank->book().pendingRecords().size(), 1u) << "nothing settled";
  EXPECT_TRUE(stopped.sent.empty());
}

TEST_F(AnchorTest, DeadPastItsWindowItIsBuiltAgain) {
  ASSERT_NO_FATAL_FAILURE(closeZero());
  const auto first = step();
  ASSERT_EQ(first.sent.size(), 1u);
  const int64_t until = bank->book().pendingRecords().begin()->second.untilSec;
  seriesAt(0, {}, static_cast<uint64_t>(until) + 1);
  const auto dead = step(until + 10);
  ASSERT_EQ(dead.plan.settle.size(), 1u);
  EXPECT_EQ(dead.plan.settle[0].outcome, SettledEffect::Outcome::Dead);
  EXPECT_FALSE(dead.built.commitment) << "not while it is pending";
  EXPECT_EQ(dead.plan.waits, "period 0's commitment is built again once its window's end is final");
  const auto rebuilt = step(until + 10);
  ASSERT_TRUE(rebuilt.built.commitment);
  EXPECT_EQ(*rebuilt.built.commitment, *first.built.commitment) << "the same commitment";
  ASSERT_EQ(rebuilt.sent.size(), 1u);
  EXPECT_NE(rebuilt.sent[0], first.sent[0]) << "in a new window";
  EXPECT_GT(bank->book().pendingRecords().begin()->second.untilSec, until);
}

TEST_F(AnchorTest, OneThatMayLandLatePaysTheFeeForTheWholeGrace) {
  terms = seriesTerms(VAULT, 20);
  seriesAt(0, {}, 140);
  ASSERT_NO_FATAL_FAILURE(closeZero());
  const auto late = step();
  ASSERT_TRUE(late.built.commitment);
  EXPECT_EQ(late.built.pay, series::lateFee(terms, BOND_HELD, terms.graceSlots, 1));
  EXPECT_GT(late.built.pay, 0u);
}

TEST_F(AnchorTest, ATotalPastTheVaultsCoverIsAStop) {
  vaultHolds(600);
  ASSERT_NO_FATAL_FAILURE(closeZero());
  const auto short_ = step();
  EXPECT_EQ(short_.built.stop, "period 0's total of 700 passes the 600 the vault holds for it");
  EXPECT_TRUE(bank->book().pendingRecords().empty());
  EXPECT_TRUE(short_.sent.empty());
}

TEST_F(AnchorTest, ABondShortOfRentHoldsTheCommitmentUntilPaidIn) {
  ASSERT_NO_FATAL_FAILURE(closeZero());
  view.accounts[BOND].wallet = fundedWallet(BOND_HELD, 0);
  const auto short_ = step();
  EXPECT_FALSE(short_.built.commitment);
  EXPECT_TRUE(short_.plan.stop.empty());
  EXPECT_NE(short_.plan.waits.find("period 0's commitment waits for rent: The bond needs "), std::string::npos)
      << short_.plan.waits;
  EXPECT_TRUE(bank->book().pendingRecords().empty());

  view.accounts[BOND].wallet = fundedWallet(BOND_HELD);
  EXPECT_TRUE(step().built.commitment) << "built once the rent is in";
}

TEST_F(AnchorTest, ItWaitsForACountedDepositsReturnToBeFinal) {
  // Deposit 1 under no reference of the bank's: its 300 goes back, and period 0 counts it.
  ASSERT_TRUE(bank->depositSeen(SeenDeposit{1, 901, 20, std::string(32, 'z'), 300}, IN_0));
  vaultHolds(1300, {vault::Deposit{901, 300, 0, 20, std::string(32, 'z')}});
  ASSERT_NO_FATAL_FAILURE(closeZero());
  EXPECT_EQ(step().plan.waits, "deposit 1's return is not in a block");

  auto record = bank->recordBuilt(RecordKind::Return, objectOf(1), "return", 10'000);
  ASSERT_TRUE(record);
  ASSERT_TRUE(bank->recordSettled(record.value().id, SettledEffect::Outcome::Included, 150));
  view.state.finalized = 149;
  EXPECT_EQ(step().plan.waits, "deposit 1's return is not final");
  view.state.finalized = 150;
  const auto built = step();
  ASSERT_TRUE(built.built.commitment) << built.plan.stop << built.plan.waits;
  EXPECT_EQ(built.built.commitment->deposits, 2u);
}

TEST_F(AnchorTest, ASeriesOfOtherPeriodsIsAStop) {
  terms.periodSlots = 50;
  seriesAt(0, {}, 140);
  ASSERT_NO_FATAL_FAILURE(closeZero());
  EXPECT_EQ(step().plan.stop, "the series' periods, kept commitments or vault are not the book's");
}

} // namespace
