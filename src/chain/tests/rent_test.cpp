// The rent ahead (projects/ledger DESIGN § 2, "Rent and fees ahead") over a scripted chain and a real bank: nothing while
// each account is paid half the weeks ahead past what its series needs; below, a transfer back to the whole weeks,
// journaled before its first send and sent again as the same bytes, settled past its window (done when the account no
// longer needs one, else dead and built again); an account short of what its series needs, and a ledger account running low, raised.

#include "TestBank.h"
#include "TestChain.h"

#include "bank/chain/Rent.h"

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
namespace series = pp::ledger::program::series;

namespace {

constexpr uint64_t SLOT = 500;
constexpr int64_t NOW_S = 1'000;
constexpr uint64_t WEEKS = 4;
/** A slot whose block starts past the window of a record built at `NOW_S`. */
constexpr uint64_t PAST_WINDOW = 5'000;

LedgerSigner signerOf(char seed) {
  auto pair = crypto::MlDsa::GenerateKeyPairFromSeed(crypto::ByteVector(32, static_cast<uint8_t>(seed)));
  EXPECT_TRUE(pair);
  return LedgerSigner{LEDGER_ACCOUNT, std::string(pair->public_key.begin(), pair->public_key.end()),
                      std::string(pair->secret_key.begin(), pair->secret_key.end())};
}

class RentTest : public ::testing::Test {
protected:
  TestChain chain{SLOT + 10};
  ScriptedView view{chain};
  LedgerSigner signer = signerOf('\x5c');
  Person receiptKey = person('\x55');
  std::filesystem::path path =
      std::filesystem::temp_directory_path() /
      (std::string("pp_bank_rent_") + ::testing::UnitTest::GetInstance()->current_test_info()->name() + ".sqlite");
  std::unique_ptr<Bank> bank;
  Rent rent{view, SERIES, signer, chain.at(0).hash, WEEKS};

  void SetUp() override {
    removeFiles();
    view.state.tip = SLOT + 10;
    view.state.finalized = SLOT + 5;
    view.chainConfig = chainRenewingDaily(1, 12);
    view.accounts[SERIES] = seriesWith(seriesTerms(VAULT, 1'000), 1, {}, SLOT);
    ProvenAccount b = bondWith(50'000, 100);
    b.block = b.slot = SLOT;
    view.accounts[BOND] = b;
    view.accounts[VAULT] = vaultWith({}, SLOT);
    ProvenAccount owner = keyedBy(signer.publicKey);
    owner.block = owner.slot = SLOT;
    owner.wallet->mBalances[ledger::AccountIds::ID_GENESIS] = 1'000'000'000'000'000;
    view.accounts[LEDGER_ACCOUNT] = owner;

    auto journal = Journal::open(path.string());
    ASSERT_TRUE(journal);
    BankConfig config;
    config.audience = "12D3KooWBank";
    config.receiptPublicKey = receiptKey.publicKey;
    config.receiptSecretKey = receiptKey.secretKey;
    config.network = "testnet";
    auto opened = Bank::open(config, makeBook(SERIES, true), std::move(journal.value()));
    ASSERT_TRUE(opened) << opened.error().message;
    bank = std::move(opened.value());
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

  void balanceOf(uint64_t account, int64_t native) {
    view.accounts[account].wallet->mBalances[ledger::AccountIds::ID_GENESIS] = native;
  }
  RentRead step(int64_t nowS = NOW_S) {
    auto read = rent.read(Rent::plan(bank->book()), nowS);
    EXPECT_TRUE(read) << read.error().message;
    auto toSend = Rent::apply(*bank, read.value());
    EXPECT_TRUE(toSend) << toSend.error().message;
    rent.send(toSend.value());
    return read.value();
  }
  ledger::Ledger::TxDefault transferIn(const std::string& packed) {
    auto record = ledger::utl::binaryUnpack<ledger::Ledger::Record>(packed);
    EXPECT_TRUE(record);
    auto typed = record.value().decode();
    EXPECT_TRUE(typed);
    return std::get<ledger::Ledger::TxDefault>(typed.value());
  }
};

TEST_F(RentTest, AccountsPaidWellAheadNeedNothing) {
  const RentRead read = step();
  EXPECT_TRUE(read.built.empty());
  EXPECT_TRUE(read.alarms.empty()) << read.alarms.front();
  ASSERT_EQ(read.standing.size(), 3u);
  for (const RentStanding& s : read.standing) {
    EXPECT_GT(s.paidThrough, s.needs) << s.what;
  }
  EXPECT_TRUE(view.sent.empty());
}

TEST_F(RentTest, AnAccountShortIsToppedUpToTheWholeWeeksOnceThenSettled) {
  balanceOf(SERIES, 0);
  RentRead read = step();
  ASSERT_EQ(read.built.size(), 1u);
  EXPECT_EQ(read.built.front().account, SERIES);
  ASSERT_EQ(view.sent.size(), 1u);
  const auto transfer = transferIn(view.sent.front());
  EXPECT_EQ(transfer.toWalletId, SERIES);
  EXPECT_EQ(transfer.fromWalletId, LEDGER_ACCOUNT);
  EXPECT_GT(transfer.amount, 0u);
  EXPECT_FALSE(read.alarms.empty()) << "short of what the series needs";

  // Not landed yet: the same bytes again, nothing new built.
  read = step();
  EXPECT_TRUE(read.built.empty());
  ASSERT_EQ(view.sent.size(), 2u);
  EXPECT_EQ(view.sent.back(), view.sent.front());

  // Landed: the series holds what it was sent, no top-up needed; settled once read past its window, when it can no
  // longer land beside a later one.
  balanceOf(SERIES, static_cast<int64_t>(transfer.amount));
  read = step();
  EXPECT_TRUE(read.settle.empty()) << "in its window";
  EXPECT_TRUE(read.built.empty());
  view.accounts[SERIES].slot = PAST_WINDOW;
  read = step();
  ASSERT_EQ(read.settle.size(), 1u);
  EXPECT_EQ(read.settle.front().outcome, SettledEffect::Outcome::Included);
  EXPECT_TRUE(read.built.empty());
  EXPECT_TRUE(read.alarms.empty()) << read.alarms.front();
  EXPECT_TRUE(Rent::plan(bank->book()).pending.empty());
}

// From review: a rent rise after a top-up landed, its target slot the same, is a new top-up; with the account and the
// target alone it was the included one's id, refused by the book every step.
TEST_F(RentTest, ARentRiseWithTheSameTargetIsANewTopUp) {
  balanceOf(SERIES, 0);
  RentRead read = step();
  ASSERT_EQ(read.built.size(), 1u);
  const uint64_t target = read.built.front().through;
  const auto first = transferIn(view.sent.front());
  balanceOf(SERIES, static_cast<int64_t>(first.amount));
  view.accounts[SERIES].slot = PAST_WINDOW;
  read = step();
  ASSERT_EQ(read.settle.size(), 1u);
  EXPECT_EQ(read.settle.front().outcome, SettledEffect::Outcome::Included);

  // The rent triples; what the series needs, and so the target, stays.
  view.chainConfig.inForce.minFeeCoefficients = {3, 3, 3};
  view.accounts[SERIES].slot = PAST_WINDOW + 1;
  const size_t sent = view.sent.size();
  read = step();
  ASSERT_EQ(read.built.size(), 1u) << "topped up again";
  EXPECT_EQ(read.built.front().through, target);
  ASSERT_EQ(view.sent.size(), sent + 1);
  const auto second = transferIn(view.sent.back());
  EXPECT_NE(second.idempotentId, first.idempotentId) << "not the landed one's id, which the chain holds";
  EXPECT_EQ(Rent::plan(bank->book()).pending.size(), 1u);
}

// From review: a top-up is settled only past its window. Read done in it (the balance enough, say after a rent drop),
// it could still land, and a top-up built after it land beside it: the account paid twice.
TEST_F(RentTest, ATopUpInItsWindowIsNotSettledByTheBalanceAlone) {
  balanceOf(SERIES, 0);
  ASSERT_EQ(step().built.size(), 1u);
  const size_t sent = view.sent.size();
  balanceOf(SERIES, 1'000'000'000);
  view.accounts[SERIES].slot = SLOT + 1;
  RentRead read = step();
  EXPECT_TRUE(read.settle.empty()) << "it can still land";
  EXPECT_EQ(Rent::plan(bank->book()).pending.size(), 1u);
  balanceOf(SERIES, 0);
  read = step();
  EXPECT_TRUE(read.built.empty()) << "none built beside the pending one";
  EXPECT_EQ(view.sent.size(), sent + 2) << "the same bytes again";
  EXPECT_EQ(view.sent.back(), view.sent.front());
}

// From review: the window's end is judged at the block the account's balance is proven at. The series read past the
// window says nothing of a bond proven at an earlier block, where the top-up may yet land after it.
TEST_F(RentTest, ATopUpIsSettledByItsOwnAccountsProofNotTheSeries) {
  balanceOf(BOND, 50'000); // its stake alone: nothing above `held` pays rent
  ASSERT_EQ(step().built.size(), 1u);
  balanceOf(BOND, 1'000'000'000);
  view.accounts[SERIES].slot = 1'000'000; // the series past the window, the bond's proof still in it
  RentRead read = step();
  EXPECT_TRUE(read.settle.empty()) << "the bond's balance is from a block in the window";
  EXPECT_EQ(Rent::plan(bank->book()).pending.size(), 1u);
  view.accounts[BOND].slot = 1'000'000;
  read = step();
  ASSERT_EQ(read.settle.size(), 1u);
  EXPECT_EQ(read.settle.front().outcome, SettledEffect::Outcome::Included);
}

TEST_F(RentTest, ATopUpDeadPastItsWindowIsBuiltAgain) {
  balanceOf(BOND, 50'000); // its stake alone: nothing above `held` pays rent
  const RentRead first = step();
  ASSERT_EQ(first.built.size(), 1u);
  view.accounts[BOND].slot = 1'000'000; // read at a block past the window, the bond still short; the series' slot stays
  const RentRead read = step();
  ASSERT_EQ(read.settle.size(), 1u);
  EXPECT_EQ(read.settle.front().outcome, SettledEffect::Outcome::Dead);
  EXPECT_TRUE(read.built.empty()) << "pending this read";
  const RentRead again = step();
  ASSERT_EQ(again.built.size(), 1u) << "built again";
  const auto objectOfBuilt = [](const BuiltRent& b) { return rentObject(b.account, b.through, b.provenSlot); };
  EXPECT_NE(objectOfBuilt(again.built.front()), objectOfBuilt(first.built.front()))
      << "a new record, not the dead one's id: its account's slot named";
}

TEST_F(RentTest, ALedgerAccountShortIsAnAlarmNotARecord) {
  balanceOf(VAULT, 0);
  balanceOf(LEDGER_ACCOUNT, 10);
  const RentRead read = step();
  EXPECT_TRUE(read.built.empty());
  EXPECT_EQ(read.ledgerBalance, 10u);
  bool topUp = false;
  bool weeks = false;
  for (const std::string& alarm : read.alarms) {
    topUp = topUp || alarm.find("rent ahead takes") != std::string::npos;
    weeks = weeks || alarm.find("weeks of its accounts' rent") != std::string::npos;
  }
  EXPECT_TRUE(topUp);
  EXPECT_TRUE(weeks);
  EXPECT_TRUE(view.sent.empty());
}

TEST_F(RentTest, ARentObjectNamesItsAccount) {
  EXPECT_EQ(rentAccountOf(rentObject(SERIES, 1234, 500)), SERIES);
  EXPECT_NE(rentObject(SERIES, 1234, 500), rentObject(SERIES, 1234, 501)) << "the account's slot named";
  EXPECT_EQ(rentAccountOf(objectOf(SERIES) + objectOf(1234)), SERIES) << "one journaled before, account and slot";
  EXPECT_FALSE(rentAccountOf(objectOf(SERIES)));
}

} // namespace
