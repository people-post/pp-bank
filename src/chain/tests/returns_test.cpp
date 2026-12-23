// The returns (projects/ledger DESIGN § 2, "A return, sent and settled") over a scripted chain and a real bank: built
// and journaled before the first send, sent again as the same bytes, settled by the vault in a block or dead, and a
// return with no record of the bank's a stop.

#include "TestBank.h"
#include "TestChain.h"

#include "bank/chain/Returns.h"
#include "bank/chain/programs/Vault.h"

#include "crypto/MlDsa.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/ledger/AccountIds.h"

#include <gtest/gtest.h>

#include <filesystem>

using namespace pp;
using namespace pp::bank::chain;
using namespace pp::bank::chain::test_chain;
using namespace pp::bank::engine;
using namespace pp::bank::engine::test_bank;
namespace vault = pp::ledger::program::vault;

namespace {

const std::string AUDIENCE = "12D3KooWBank";
constexpr int64_t NOW_MS = 50'000;
constexpr int64_t NOW_S = NOW_MS / 1000;

LedgerSigner ledgerSigner() {
  auto pair = crypto::MlDsa::GenerateKeyPairFromSeed(crypto::ByteVector(32, 0x5b));
  EXPECT_TRUE(pair);
  return LedgerSigner{1'000'123, std::string(pair->public_key.begin(), pair->public_key.end()),
                      std::string(pair->secret_key.begin(), pair->secret_key.end())};
}

class ReturnsTest : public ::testing::Test {
protected:
  TestChain chain{1};
  ScriptedView view{chain};
  Person receiptKey = person('\x55');
  std::filesystem::path path =
      std::filesystem::temp_directory_path() /
      (std::string("pp_bank_returns_") + ::testing::UnitTest::GetInstance()->current_test_info()->name() + ".sqlite");
  std::unique_ptr<Bank> bank;
  Returns returns{view, VAULT, ledgerSigner(), std::string(32, '\x01')};

  void SetUp() override {
    removeFiles();
    view.chainConfig = chainWith(1, 12);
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
    // A deposit under no reference of the bank's: 700 to return whole.
    ASSERT_TRUE(bank->depositSeen(SeenDeposit{0, 900, 10, std::string(32, 'z'), 700}, NOW_MS));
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
  /** The vault at `slot`, deposit 0 with `returning` of it queued. */
  void vaultAt(uint64_t slot, uint64_t returning) {
    view.accounts[VAULT] = vaultWith({vault::Deposit{900, 700, returning, 10, std::string(32, 'z')}}, slot);
  }
  /** One step, as the ledger link runs it. */
  std::pair<ReturnsRead, std::vector<ReturnSent>> step() {
    const ReturnsPlan plan = Returns::plan(bank->book());
    auto read = returns.read(plan, NOW_S);
    EXPECT_TRUE(read) << read.error().message;
    auto toSend = Returns::apply(*bank, read.value());
    EXPECT_TRUE(toSend) << toSend.error().message;
    return {read.value(), returns.send(toSend.value())};
  }
  /** What a sent record returns. */
  programs::DepositReturn returnIn(const std::string& packed) {
    auto record = ledger::utl::binaryUnpack<ledger::Ledger::Record>(packed);
    EXPECT_TRUE(record);
    auto typed = record.value().decode();
    EXPECT_TRUE(typed);
    return programs::returnOf(std::get<ledger::Ledger::TxProgramCall>(typed.value()).meta).value();
  }
};

TEST_F(ReturnsTest, AReturnIsJournaledThenSentAgainAsTheSameBytes) {
  vaultAt(50, 0);
  auto [read, sent] = step();
  ASSERT_EQ(read.built.size(), 1u);
  ASSERT_EQ(sent.size(), 1u);
  EXPECT_EQ(sent[0].deposit, 0u);
  ASSERT_EQ(view.sent.size(), 1u);
  EXPECT_EQ(returnIn(view.sent[0]), (programs::DepositReturn{0, 0})) << "down to what it credited: nothing";
  ASSERT_EQ(bank->book().pendingRecords().size(), 1u) << "journaled before the send";
  EXPECT_EQ(bank->book().pendingRecords().begin()->second.bytes, view.sent[0]);

  auto [again, resent] = step();
  EXPECT_TRUE(again.built.empty()) << "pending: never rebuilt";
  ASSERT_EQ(view.sent.size(), 2u);
  EXPECT_EQ(view.sent[1], view.sent[0]) << "the same bytes";
}

TEST_F(ReturnsTest, AReturnSettlesInABlockByTheVault) {
  vaultAt(50, 0);
  step();
  vaultAt(60, 700);
  view.accounts[VAULT].block = 42;
  auto [read, sent] = step();
  ASSERT_EQ(read.settle.size(), 1u);
  EXPECT_EQ(read.settle[0].outcome, SettledEffect::Outcome::Included);
  EXPECT_TRUE(sent.empty());
  EXPECT_TRUE(bank->book().returnsOwed().empty());
  EXPECT_EQ(bank->book().includedAt(read.settle[0].id), std::optional<uint64_t>(42));
}

TEST_F(ReturnsTest, ADeadReturnIsBuiltAgain) {
  vaultAt(50, 0);
  step();
  const int64_t until = bank->book().pendingRecords().begin()->second.untilSec;
  vaultAt(static_cast<uint64_t>(until), 0);
  EXPECT_TRUE(step().first.settle.empty()) << "a block in its window may still hold it";
  vaultAt(static_cast<uint64_t>(until) + 1, 0);
  auto [read, sent] = step();
  ASSERT_EQ(read.settle.size(), 1u);
  EXPECT_EQ(read.settle[0].outcome, SettledEffect::Outcome::Dead);
  EXPECT_TRUE(sent.empty());
  EXPECT_EQ(bank->book().returnsOwed().size(), 1u) << "still owed";
  EXPECT_EQ(step().first.built.size(), 1u) << "built again, its old window past";
}

TEST_F(ReturnsTest, AReturnWithNoRecordOfTheBanksStops) {
  vaultAt(50, 700);
  auto [read, sent] = step();
  EXPECT_NE(read.stop.find("no record of the bank's"), std::string::npos) << read.stop;
  EXPECT_TRUE(read.everyPiece) << "a doubt about the bank's ledger key";
  EXPECT_TRUE(sent.empty());
  EXPECT_TRUE(view.sent.empty());
}

} // namespace
