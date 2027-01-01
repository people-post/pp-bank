// `pp-bank setup`'s run (projects/ledger DESIGN § 2, "Setup, step by step") over a scripted chain and a real bank: the
// settings as the setup's terms; each new thing said once; a stop, an interrupt and done each ending it.

#include "TestBank.h"
#include "TestChain.h"

#include "bank/host/SetupRun.h"

#include "crypto/MlDsa.h"
#include "ledger/ledger/AccountIds.h"
#include "ledger/program/BuiltIn.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

using namespace pp;
using namespace pp::bank::chain;
using namespace pp::bank::chain::test_chain;
using namespace pp::bank::engine;
using namespace pp::bank::engine::test_bank;
using namespace pp::bank::host;
using ledger::program::BuiltIn;
/** gtest's fixtures have a `Setup` of their own. */
using ChainSetup = pp::bank::chain::Setup;

namespace {

constexpr uint64_t FIRST = ledger::AccountIds::ID_FIRST_USER;
constexpr uint64_t SLOT = 500;

LedgerSigner signerOf(char seed) {
  auto pair = crypto::MlDsa::GenerateKeyPairFromSeed(crypto::ByteVector(32, static_cast<uint8_t>(seed)));
  EXPECT_TRUE(pair);
  return LedgerSigner{FIRST + 123, std::string(pair->public_key.begin(), pair->public_key.end()),
                      std::string(pair->secret_key.begin(), pair->secret_key.end())};
}

ChainConfig chainWithPrograms() {
  ChainConfig out = chainWith(1, 12);
  out.inForce.programs.enabled = {BuiltIn::SERIES, BuiltIn::BOND, BuiltIn::VAULT}; // ascending
  out.inForce.programs.params.push_back({BuiltIn::SERIES, ledger::program::series::Params{}.encode()});
  out.inForce.programs.params.push_back({BuiltIn::VAULT, ledger::program::vault::Params{}.encode()});
  out.inForce.programs.params.push_back({BuiltIn::BOND, ledger::program::bond::Params{}.encode()});
  return out;
}

ProvenAccount madeAs(uint64_t program, const std::string& terms, uint64_t held = 0) {
  ledger::ProgramAccount account;
  account.program = program;
  account.terms = terms;
  account.held = held;
  ProvenAccount proven;
  proven.block = SLOT;
  proven.slot = SLOT;
  proven.wallet = ledger::Wallet{};
  proven.attachment = account.ltsToString();
  return proven;
}

class SetupRunTest : public ::testing::Test {
protected:
  TestChain chain{SLOT + 10};
  ScriptedView view{chain};
  LedgerSigner signer = signerOf('\x5c');
  Person receiptKey = person('\x55');
  std::filesystem::path path =
      std::filesystem::temp_directory_path() /
      (std::string("pp_bank_setup_run_") + ::testing::UnitTest::GetInstance()->current_test_info()->name() + ".sqlite");
  std::unique_ptr<Bank> bank;
  HostConfig config;
  std::vector<std::string> said;
  int pauses{0};
  int interruptAfter{1000};
  int64_t now{1'000};

  void SetUp() override {
    removeFiles();
    config.book.series = FIRST + 7;
    config.book.vault = FIRST + 9;
    config.book.bond = FIRST + 11;
    config.book.startSlot = 10'000;
    config.book.periodSlots = 3'600;
    config.book.deadlineSlots = 1'000;
    config.book.graceSlots = 86'400;
    config.book.kept = 16;
    config.book.leastDeposit = 100;
    config.book.clock = SlotClock{0, 1000};
    config.ledger = LedgerSettings{};
    config.ledger->account = signer.account;
    config.setup.stake = 50'000;
    config.setup.depositsKept = 8;
    config.setup.payoutsKept = 8;

    view.state.tip = SLOT + 10;
    view.state.finalized = SLOT + 5;
    view.chainConfig = chainWithPrograms();

    auto journal = Journal::open(path.string());
    ASSERT_TRUE(journal);
    BankConfig bankConfig;
    bankConfig.audience = "12D3KooWBank";
    bankConfig.receiptPublicKey = receiptKey.publicKey;
    bankConfig.receiptSecretKey = receiptKey.secretKey;
    bankConfig.network = "testnet";
    auto opened = Bank::open(bankConfig, makeBook(SERIES, true), std::move(journal.value()));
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

  SetupEnd run() {
    ChainSetup setup(view, setupTermsOf(config, receiptKey.publicKey), signer, chain.at(0).hash);
    return stepSetup(
        setup, view, *bank, [this] { return now; }, [this] { return pauses >= interruptAfter; }, [this] { ++pauses; },
        [this](const std::string& line) { said.push_back(line); });
  }
};

TEST_F(SetupRunTest, TheSettingsAreTheSetupsTerms) {
  config.setup.proverShare = 500;
  config.ledger->rentWeeks = 6;
  const SetupTerms t = setupTermsOf(config, receiptKey.publicKey);
  EXPECT_EQ(t.ledgerAccount, signer.account);
  EXPECT_EQ(t.series, config.book.series);
  EXPECT_EQ(t.vault, config.book.vault);
  EXPECT_EQ(t.bond, config.book.bond);
  EXPECT_EQ(t.periodSlots, 3'600u);
  EXPECT_EQ(t.kept, 16u);
  EXPECT_EQ(t.receiptKey, receiptKey.publicKey);
  EXPECT_EQ(t.stake, 50'000u);
  EXPECT_EQ(t.proverShare, 500u);
  EXPECT_EQ(t.rentWeeks, 6u);
}

TEST_F(SetupRunTest, WhatItWaitsForIsSaidOnceAndAnInterruptEndsIt) {
  interruptAfter = 3;
  EXPECT_EQ(run(), SetupEnd::Interrupted);
  ASSERT_EQ(said.size(), 1u);
  EXPECT_NE(said.front().find("is not on the chain"), std::string::npos) << said.front();
  EXPECT_EQ(pauses, 3);
}

TEST_F(SetupRunTest, AStopEndsItAndSaysWhy) {
  view.accounts[signer.account] = keyedBy(signerOf('\x5d').publicKey);
  EXPECT_EQ(run(), SetupEnd::Stopped);
  ASSERT_EQ(said.size(), 1u);
  EXPECT_NE(said.front().find("not keyed by the bank's ledger key alone"), std::string::npos) << said.front();
}

// A refusal carries the node's words: setup says them as one line of valid UTF-8, whatever the node sent.
TEST_F(SetupRunTest, ANodesWordsAreSaidAsOneCleanLine) {
  view.accounts[signer.account] = keyedBy(signer.publicKey);
  view.accounts[signer.account].wallet->mBalances[ledger::AccountIds::ID_GENESIS] = 1'000'000'000'000;
  view.answer = SendResult{Sent::Refused, "Transaction refused:\nFee below\xFF the minimum\xC3", true};
  interruptAfter = 1;
  EXPECT_EQ(run(), SetupEnd::Interrupted);
  const auto refused = std::find_if(said.begin(), said.end(), [](const std::string& line) {
    return line.find("the chain refused a record: Transaction refused: Fee below") != std::string::npos;
  });
  EXPECT_NE(refused, said.end()) << ::testing::PrintToString(said);
  for (const std::string& line : said) {
    EXPECT_EQ(line.find('\n'), std::string::npos) << line;
    EXPECT_EQ(line.find('\xFF'), std::string::npos) << line;
    EXPECT_EQ(line.find('\xC3'), std::string::npos) << line;
  }
}

TEST_F(SetupRunTest, ARecordPastItsWindowIsNotSentAgain) {
  view.accounts[signer.account] = keyedBy(signer.publicKey);
  view.accounts[signer.account].wallet->mBalances[ledger::AccountIds::ID_GENESIS] = 1'000'000'000'000;
  interruptAfter = 1;
  EXPECT_EQ(run(), SetupEnd::Interrupted);
  ASSERT_EQ(view.sent.size(), 1u) << "the series' record, built and sent";
  pauses = 0;
  EXPECT_EQ(run(), SetupEnd::Interrupted);
  EXPECT_EQ(view.sent.size(), 2u) << "still in its window: the same bytes again";
  EXPECT_EQ(view.sent[1], view.sent[0]);
  now += RECORD_WINDOW_SECONDS;
  pauses = 0;
  EXPECT_EQ(run(), SetupEnd::Interrupted);
  EXPECT_EQ(view.sent.size(), 2u) << "past its window: not sent, it waits to be settled dead";
}

TEST_F(SetupRunTest, ARecordInABlockNotYetFinalIsNotSentAgain) {
  view.accounts[signer.account] = keyedBy(signer.publicKey);
  view.accounts[signer.account].wallet->mBalances[ledger::AccountIds::ID_GENESIS] = 1'000'000'000'000;
  interruptAfter = 1;
  EXPECT_EQ(run(), SetupEnd::Interrupted);
  ASSERT_EQ(view.sent.size(), 1u);
  auto rules = recordRulesOf(view.chainConfig);
  ASSERT_TRUE(rules);
  auto made = setupMade(setupTermsOf(config, receiptKey.publicKey), rules.value());
  ASSERT_TRUE(made) << made.error().message;
  view.accounts[config.book.series] = madeAs(BuiltIn::SERIES, made.value().series.encode());
  view.accounts[config.book.series].block = view.state.tip; // above the finalized height
  pauses = 0;
  EXPECT_EQ(run(), SetupEnd::Interrupted);
  EXPECT_EQ(view.sent.size(), 1u) << "in a block: it waits to be final, not sent again";
  EXPECT_NE(said.back().find("not a final one yet"), std::string::npos) << said.back();
}

TEST_F(SetupRunTest, ItIsDoneOnceTheThreeAreInAFinalBlock) {
  view.accounts[signer.account] = keyedBy(signer.publicKey);
  auto rules = recordRulesOf(view.chainConfig);
  ASSERT_TRUE(rules);
  auto made = setupMade(setupTermsOf(config, receiptKey.publicKey), rules.value());
  ASSERT_TRUE(made) << made.error().message;
  view.accounts[config.book.series] = madeAs(BuiltIn::SERIES, made.value().series.encode());
  view.accounts[config.book.vault] = madeAs(BuiltIn::VAULT, made.value().vault.encode());
  view.accounts[config.book.bond] = madeAs(BuiltIn::BOND, made.value().bond.encode(), config.setup.stake);
  EXPECT_EQ(run(), SetupEnd::Done);
  ASSERT_FALSE(said.empty());
  EXPECT_NE(said.back().find("are made"), std::string::npos) << said.back();
  EXPECT_TRUE(view.sent.empty());
}

} // namespace

namespace {

TEST(SetupCloseTest, TheBankClosesWithItsOpenPeriodOnce) {
  const auto dir = std::filesystem::temp_directory_path() / "pp_bank_setup_close";
  std::filesystem::remove_all(dir);
  HostConfig config;
  config.dataDir = dir.string();
  config.book.series = SERIES;
  config.book.vault = VAULT;
  config.book.periodSlots = 100;
  config.book.clock = SlotClock{0, 1000};
  EXPECT_FALSE(closeBank(config, {}, 250'000)) << "a bank with no ledger has nothing to close on";

  // The chain has closed none of its periods: period 0 is the book's open one.
  config.ledger = LedgerSettings{};
  auto closed = closeBank(config, {}, 250'000);
  ASSERT_TRUE(closed) << closed.error().message;
  EXPECT_EQ(closed.value().rfind("the bank closes with period 0:", 0), 0u) << closed.value();
  auto again = closeBank(config, 0, 260'000);
  ASSERT_TRUE(again) << "the same again changes nothing: " << again.error().message;
  auto other = closeBank(config, 3, 260'000);
  ASSERT_FALSE(other) << "another period, once closing";
  EXPECT_EQ(other.error().message, "closing: the bank closes with period 0 already");
  std::filesystem::remove_all(dir);
}

// DESIGN § 2, "A refusal is a node's word; the stop is the bank's": the setup's records go the same way.
TEST_F(SetupRunTest, ARecordRefusedByNameTwoWindowsInARowStopsTheSetup) {
  view.accounts[signer.account] = keyedBy(signer.publicKey);
  view.accounts[signer.account].wallet->mBalances[ledger::AccountIds::ID_GENESIS] = 1'000'000'000'000;
  view.answer = SendResult{Sent::Refused, "Transaction refused: Fee below the minimum", true};
  config.book.startSlot = 1'000'000; // ahead of the windows the test runs through
  ChainSetup setup(view, setupTermsOf(config, receiptKey.publicKey), signer, chain.at(0).hash);
  // Each pause a window later: the series proven absent at a final block past it, so its record is dead and built again.
  const auto windowOn = [this] {
    ++pauses;
    now += RECORD_WINDOW_SECONDS + 120;
    const uint64_t slot = static_cast<uint64_t>(now);
    chain.grow(slot);
    view.state.tip = view.state.finalized = slot;
    ProvenAccount absent; // the series still not on the chain, proven so at the newest block
    absent.block = absent.slot = slot;
    view.accounts[config.book.series] = absent;
  };
  const SetupEnd end = stepSetup(
      setup, view, *bank, [this] { return now; }, [this] { return pauses >= 12; }, windowOn,
      [this](const std::string& line) { said.push_back(line); });
  EXPECT_EQ(end, SetupEnd::Stopped);
  ASSERT_FALSE(said.empty());
  EXPECT_NE(said.back().find("twice"), std::string::npos) << said.back();
  EXPECT_NE(said.back().find("Fee below the minimum"), std::string::npos) << said.back();
}

} // namespace
