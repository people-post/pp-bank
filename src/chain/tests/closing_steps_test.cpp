// The close after `setup close` (projects/ledger DESIGN § 2, "Closing, step by step") over a scripted chain and a real
// bank: nothing while the bank isn't closing; the vault's `close` once the final commitment has stood its wait with no
// challenge open, over the bank's own tree (split at the shard level when deeper), journaled before its first send and
// sent again as the same bytes, settled once the vault shows it; another final commitment a stop; then each deposit
// the final commitment doesn't count refunded, and the bond released.

#include "TestBank.h"
#include "TestChain.h"

#include "bank/chain/Closing.h"
#include "bank/chain/programs/Vault.h"
#include "bank/contract/Calls.h"
#include "bank/engine/PeriodTree.h"

#include "crypto/MlDsa.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/ledger/AccountIds.h"
#include "ledger/program/Bond.h"
#include "ledger/program/Distribution.h"
#include "ledger/program/Owner.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <set>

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
using pp::bank::contract::WithdrawFields;

namespace {

const std::string AUDIENCE = "12D3KooWBank";
constexpr int64_t IN_0 = 50'000;
constexpr int64_t IN_1 = 150'000;
constexpr int64_t NOW_S = IN_1 / 1000;
// The final commitment's block, the bond's release delay and check window: the vault closes from FINAL + 50.
constexpr uint64_t FINAL = 160;
constexpr uint64_t RELEASE_DELAY = 50;
constexpr uint64_t CHECK_WINDOW = 10;

LedgerSigner ledgerSigner() {
  auto pair = crypto::MlDsa::GenerateKeyPairFromSeed(crypto::ByteVector(32, 0x5c));
  EXPECT_TRUE(pair);
  return LedgerSigner{LEDGER_ACCOUNT, std::string(pair->public_key.begin(), pair->public_key.end()),
                      std::string(pair->secret_key.begin(), pair->secret_key.end())};
}

class ClosingStepsTest : public ::testing::Test {
protected:
  TestChain chain{1};
  ScriptedView view{chain};
  Person receiptKey = person('\x55');
  Person alice = person('\x21');
  std::filesystem::path path =
      std::filesystem::temp_directory_path() /
      (std::string("pp_bank_closing_") + ::testing::UnitTest::GetInstance()->current_test_info()->name() + ".sqlite");
  std::unique_ptr<Bank> bank;
  Closing closing{view, SERIES, ledgerSigner(), std::string(32, '\x01')};
  series::Terms terms = seriesTerms(VAULT);

  void SetUp() override {
    removeFiles();
    view.state.finalized = 1000;
    view.chainConfig = chainWith(1, 12);
    openBank();
    vaultAt(vault::Phase::Open, FINAL);
    bondAt(bond::Status::Open, 0, FINAL);
    seriesEnded(FINAL);
  }
  /** A bank from an empty journal: alice's 700 credited in period 0 (and `withdrawn` of it withdrawn), closed with it. */
  void openBank(uint64_t withdrawn = 0) {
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
    // Alice's 700 credited in period 0, the period the bank closes with.
    ASSERT_TRUE(bank->depositSeen(SeenDeposit{0, 900, 10, ref, 700}, IN_0));
    if (withdrawn > 0) {
      OwnedLeaf leaf = bank->book().account(alice.id)->leaf;
      leaf.bringTo(0);
      const uint64_t fee = 3;
      const auto answer =
          send(alice, WithdrawFields{"w", withdrawn, 1234,
                                     authorize(alice, leaf, withdrawn + fee,
                                               ledger::program::owned::payoutPurpose(VAULT, withdrawn, 1234))});
      ASSERT_EQ(answer.status, 200) << answer.json;
    }
    ASSERT_TRUE(bank->closing(0, IN_0));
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
  /** Period 0's tree as the bank built it. */
  ledger::program::Tree finalTree() {
    auto tree = periodTree(*bank->book().closedPeriod(0));
    EXPECT_TRUE(tree);
    return tree.value();
  }
  /** The series ended with period 0 committed at `FINAL` (with `root`, the bank's unless given), read at `slot`. */
  void seriesEnded(uint64_t slot, std::optional<std::string> root = {}) {
    const auto tree = finalTree();
    const series::Kept kept{0, root.value_or(tree.root().hash), tree.root().sum, tree.depth(), 0, 1, FINAL, FINAL};
    view.accounts[SERIES] = seriesWith(terms, 1, {kept}, slot, true);
  }
  /** The vault in `phase` at `slot`: alice's deposit 0, counted, and deposit 1 of 300 after it. */
  void vaultAt(vault::Phase phase, uint64_t slot, uint64_t refundFrom = 0) {
    VaultSpec spec;
    spec.deposits = {vault::Deposit{900, 700, 0, 10, std::string(32, 'r')},
                     vault::Deposit{901, 300, 0, 130, std::string(32, 's')}};
    spec.slot = slot;
    spec.held = 1000;
    spec.phase = phase;
    spec.refundFrom = refundFrom;
    view.accounts[VAULT] = vaultOf(spec);
  }
  /** The bond in `status` at `slot`, with `open` challenges. */
  void bondAt(bond::Status status, uint32_t open, uint64_t slot) {
    ProvenAccount proven = bondWith(50'000, CHECK_WINDOW);
    ledger::ProgramAccount account;
    ASSERT_TRUE(account.ltsFromString(proven.attachment));
    auto t = bond::Terms::decode(account.terms);
    ASSERT_TRUE(t);
    t.value().releaseDelaySlots = RELEASE_DELAY;
    account.terms = t.value().encode();
    bond::State state;
    state.status = status;
    state.openChallenges = open;
    account.storage["state"] = state.encode();
    proven.attachment = account.ltsToString();
    proven.block = proven.slot = slot;
    view.accounts[BOND] = proven;
  }
  /** Every account read at `slot`. */
  void readAt(uint64_t slot, vault::Phase phase = vault::Phase::Open, bond::Status status = bond::Status::Open) {
    vaultAt(phase, slot, phase == vault::Phase::Open ? 0 : 1);
    bondAt(status, 0, slot);
    seriesEnded(slot);
  }
  ClosingRead step(int64_t nowS = NOW_S) {
    auto read = closing.read(Closing::plan(bank->book()), nowS);
    EXPECT_TRUE(read) << read.error().message;
    auto toSend = Closing::apply(*bank, read.value());
    EXPECT_TRUE(toSend) << toSend.error().message;
    closing.send(toSend.value());
    return read.value();
  }
  ledger::Ledger::TxProgramCall callIn(const std::string& packed) {
    auto record = ledger::utl::binaryUnpack<ledger::Ledger::Record>(packed);
    EXPECT_TRUE(record);
    auto typed = record.value().decode();
    EXPECT_TRUE(typed);
    return std::get<ledger::Ledger::TxProgramCall>(typed.value());
  }
};

TEST_F(ClosingStepsTest, NothingWhileTheBankIsntClosing) {
  bank.reset();
  removeFiles();
  auto journal = Journal::open(path.string());
  ASSERT_TRUE(journal);
  BankConfig config;
  config.audience = AUDIENCE;
  config.receiptPublicKey = receiptKey.publicKey;
  config.receiptSecretKey = receiptKey.secretKey;
  config.network = "testnet";
  auto opened = Bank::open(config, makeBook(SERIES, true), std::move(journal.value()));
  ASSERT_TRUE(opened);
  bank = std::move(opened.value());
  const ClosingRead read = step();
  EXPECT_TRUE(read.waits.empty());
  EXPECT_TRUE(read.built.empty());
  EXPECT_TRUE(view.sent.empty());
}

TEST_F(ClosingStepsTest, TheVaultClosesOverTheBanksTreeOnceItsWaitHasPassed) {
  view.accounts[SERIES] = seriesWith(terms, 0, {}, FINAL);
  EXPECT_EQ(step().waits, "period 0's commitment, the final one, is not in a block yet");

  readAt(FINAL + RELEASE_DELAY - 1);
  EXPECT_EQ(step().waits, "the vault closes from slot 210");
  EXPECT_TRUE(view.sent.empty());

  readAt(FINAL + RELEASE_DELAY);
  ClosingRead read = step();
  ASSERT_EQ(read.built.size(), 1u);
  EXPECT_EQ(read.built[0].kind, RecordKind::Close);
  ASSERT_EQ(view.sent.size(), 1u);
  const auto call = callIn(view.sent[0]);
  EXPECT_EQ(call.toWalletId, VAULT);
  EXPECT_EQ(call.method, vault::M_CLOSE);
  ASSERT_EQ(call.newAccountIds.size(), 1u) << "the tree fits one distribution";
  EXPECT_EQ(call.newAccountIds, distributionIds(VAULT, NOW_S, 1));
  auto settlement = bond::Settlement::decode(call.meta);
  ASSERT_TRUE(settlement);
  EXPECT_TRUE(settlement.value().shards.empty());

  // Pending: the same bytes again, nothing new built.
  read = step();
  EXPECT_TRUE(read.built.empty());
  ASSERT_EQ(view.sent.size(), 2u);
  EXPECT_EQ(view.sent[1], view.sent[0]);

  // Closed (by the bank or anyone): settled.
  readAt(FINAL + RELEASE_DELAY + 5, vault::Phase::Closed);
  read = step();
  ASSERT_FALSE(read.settle.empty());
  EXPECT_EQ(read.settle[0].outcome, SettledEffect::Outcome::Included);
}

// A close may make fewer distributions than it names (PG051): none when nothing is left after the cut, when the
// tree's total is 0, or when the rents would take what is left. It names the same ids whatever the vault holds.
TEST_F(ClosingStepsTest, TheCloseNamesItsDistributionsWhateverTheVaultHasLeft) {
  readAt(FINAL + RELEASE_DELAY);
  VaultSpec empty;
  empty.deposits = {vault::Deposit{900, 700, 0, 10, std::string(32, 'r')}};
  empty.slot = FINAL + RELEASE_DELAY;
  empty.held = 0; // every holder withdrew: nothing left after the cut
  view.accounts[VAULT] = vaultOf(empty);
  ClosingRead read = step();
  ASSERT_EQ(read.built.size(), 1u) << read.stop << read.waits;
  ASSERT_EQ(view.sent.size(), 1u);
  EXPECT_EQ(callIn(view.sent[0]).newAccountIds, distributionIds(VAULT, NOW_S, 1)) << "named, whether made or not";
}

TEST(VaultCloseTest, AnEmptyTreeStillNamesAndPricesItsOneDistribution) {
  programs::VaultClose close;
  close.root = ledger::program::Node{std::string(32, '\x07'), 0};
  close.ids = {ledger::AccountIds::ID_FIRST_USER + 5};
  const CallRecord call = programs::closeCall(VAULT, close);
  EXPECT_EQ(call.newAccountIds, close.ids);
  EXPECT_EQ(call.made.size(), 1u) << "priced at its largest; the chain may make none";
}

TEST_F(ClosingStepsTest, AChallengeOpenHoldsTheClose) {
  readAt(FINAL + RELEASE_DELAY);
  bondAt(bond::Status::Open, 2, FINAL + RELEASE_DELAY);
  EXPECT_EQ(step().waits, "the vault closes once the bond's 2 challenge(s) end");
  EXPECT_TRUE(view.sent.empty());
}

TEST_F(ClosingStepsTest, TheVaultClosesOnlyOnceItHoldsEveryPayoutTheBookOwes) {
  bank.reset();
  removeFiles();
  openBank(500); // alice's withdrawal debited in the final tree, its `withdraw` not held by the vault
  ASSERT_EQ(bank->book().owedPayouts().size(), 1u);
  const uint64_t seq = bank->book().owedPayouts().front().seq;

  // The link stopped across the wait, and long past it: still no close while the vault doesn't hold the payout.
  readAt(FINAL + 10 * RELEASE_DELAY);
  ClosingRead read = step();
  EXPECT_EQ(read.waits, "the vault closes once it holds the 1 payout(s) the book owes");
  EXPECT_TRUE(read.built.empty());
  EXPECT_TRUE(view.sent.empty());

  // Held: the close.
  ASSERT_TRUE(bank->withdrawn(seq, 0));
  read = step();
  ASSERT_EQ(read.built.size(), 1u) << read.waits << read.stop;
  EXPECT_EQ(read.built[0].kind, RecordKind::Close);
}

TEST_F(ClosingStepsTest, AnotherFinalCommitmentThanTheBanksIsAStop) {
  readAt(FINAL + RELEASE_DELAY);
  seriesEnded(FINAL + RELEASE_DELAY, std::string(32, '\x7e'));
  ClosingRead read = step();
  EXPECT_EQ(read.stop, "period 0's tree is not the final commitment the series keeps");
  EXPECT_TRUE(read.everyPiece) << "a commitment of the bank's ledger key the bank did not make";
  EXPECT_TRUE(view.sent.empty());

  // Ended with another period than the bank closes with: the same.
  const auto tree = finalTree();
  view.accounts[SERIES] =
      seriesWith(terms, 2, {series::Kept{1, tree.root().hash, tree.root().sum, tree.depth(), 0, 1, FINAL, FINAL}},
                 FINAL + RELEASE_DELAY, true);
  read = step();
  EXPECT_EQ(read.stop, "the series ended with period 1, but the bank closes with period 0");
  EXPECT_TRUE(read.everyPiece);
  EXPECT_TRUE(view.sent.empty());
}

TEST_F(ClosingStepsTest, ADeeperTreeIsSplitAtTheShardLevel) {
  ledger::program::distribution::Params params;
  params.shardLeaves = 1; // a shard of one leaf: every leaf its own distribution
  view.chainConfig.inForce.programs.params.push_back(
      ledger::ProgramParams{ledger::program::BuiltIn::DISTRIBUTION, params.encode()});
  const auto tree = finalTree();
  ASSERT_GT(tree.depth(), 0u);
  readAt(FINAL + RELEASE_DELAY);
  ASSERT_EQ(step().built.size(), 1u);
  const auto call = callIn(view.sent.at(0));
  auto settlement = bond::Settlement::decode(call.meta);
  ASSERT_TRUE(settlement);
  EXPECT_EQ(settlement.value().shards, tree.level(0));
  size_t nonEmpty = 0;
  for (const auto& node : tree.level(0)) {
    nonEmpty += node.sum != 0 ? 1 : 0;
  }
  EXPECT_EQ(call.newAccountIds.size(), nonEmpty);
}

TEST_F(ClosingStepsTest, ACloseLargerThanARecordMayCarryIsAStop) {
  ledger::program::distribution::Params params;
  params.shardLeaves = 1;
  view.chainConfig.inForce.programs.params.push_back(
      ledger::ProgramParams{ledger::program::BuiltIn::DISTRIBUTION, params.encode()});
  view.chainConfig.inForce.maxCustomMetaSize = 200; // a small network: the shards and their created records don't fit
  readAt(FINAL + RELEASE_DELAY);
  const ClosingRead read = step();
  EXPECT_EQ(read.stop.rfind("the vault's close: the chain would refuse it: ", 0), 0u) << read.stop << read.waits;
  EXPECT_TRUE(read.built.empty());
  EXPECT_TRUE(view.sent.empty());
}

TEST_F(ClosingStepsTest, OnceClosedTheUncountedDepositIsRefundedAndTheBondReleased) {
  readAt(FINAL + RELEASE_DELAY, vault::Phase::Closed);
  ClosingRead read = step();
  ASSERT_EQ(read.built.size(), 2u);
  EXPECT_EQ(read.built[0].kind, RecordKind::Refund);
  EXPECT_EQ(read.built[0].object, objectOf(1));
  EXPECT_EQ(read.built[1].kind, RecordKind::Release);
  ASSERT_EQ(view.sent.size(), 2u);
  std::set<uint16_t> methods;
  for (const std::string& sent : view.sent) {
    methods.insert(callIn(sent).method);
  }
  EXPECT_EQ(methods, (std::set<uint16_t>{vault::M_REFUND, bond::M_RELEASE}));

  // The bond released: the bank is closed, the release settled.
  readAt(FINAL + RELEASE_DELAY + 5, vault::Phase::Closed, bond::Status::Released);
  read = step();
  EXPECT_TRUE(read.closed);
  EXPECT_EQ(read.waits, "the bank is closed: its vault closed and its bond released");
  bool released = false;
  for (const Settle& s : read.settle) {
    released = released ||
               (s.id == recordId(RecordKind::Release, objectOf(BOND)) && s.outcome == SettledEffect::Outcome::Included);
  }
  EXPECT_TRUE(released);
}

TEST_F(ClosingStepsTest, DistributionIdsAreUsersDistinctAndTheSameForTheSameRecord) {
  const auto ids = distributionIds(VAULT, NOW_S, 64);
  EXPECT_EQ(std::set<uint64_t>(ids.begin(), ids.end()).size(), 64u);
  for (const uint64_t id : ids) {
    EXPECT_GE(id, ledger::AccountIds::ID_FIRST_USER);
    EXPECT_LT(id, ledger::AccountIds::ID_LIMIT);
  }
  EXPECT_EQ(distributionIds(VAULT, NOW_S, 64), ids);
  EXPECT_NE(distributionIds(VAULT, NOW_S + 1, 1).front(), ids.front()) << "built again, other ids";
}

} // namespace
