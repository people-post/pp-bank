// The setup (projects/ledger DESIGN § 2, "Setup, step by step") over a scripted chain and a real bank: the ledger
// account first; the series, the vault and the bond in order, each once the one before is in a final block, each
// checked by the program's own `checkCreate` and funded through its rent; the follower's start journaled before the
// bond's first send; a record dead built again; an id taken, or terms with no room for finality, a stop.

#include "TestBank.h"
#include "TestChain.h"

#include "bank/chain/Setup.h"

#include "crypto/MlDsa.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/ledger/AccountIds.h"
#include "ledger/program/BuiltIn.h"

#include <gtest/gtest.h>

#include <filesystem>

using namespace pp;
using namespace pp::bank::chain;
using namespace pp::bank::chain::test_chain;
using namespace pp::bank::engine;
using namespace pp::bank::engine::test_bank;
namespace series = pp::ledger::program::series;
namespace vault = pp::ledger::program::vault;
namespace bond = pp::ledger::program::bond;
using ledger::program::BuiltIn;
/** gtest's fixtures have a `Setup` of their own. */
using ChainSetup = pp::bank::chain::Setup;

namespace {

constexpr uint64_t ID_SERIES = ledger::AccountIds::ID_FIRST_USER + 7;
constexpr uint64_t ID_VAULT = ledger::AccountIds::ID_FIRST_USER + 9;
constexpr uint64_t ID_BOND = ledger::AccountIds::ID_FIRST_USER + 11;
constexpr uint64_t OWNER = ledger::AccountIds::ID_FIRST_USER + 123;
constexpr uint64_t SLOT = 500;
constexpr int64_t NOW_S = 1'000;
constexpr int64_t PLENTY = 1'000'000'000'000;

LedgerSigner signerOf(char seed) {
  auto pair = crypto::MlDsa::GenerateKeyPairFromSeed(crypto::ByteVector(32, static_cast<uint8_t>(seed)));
  EXPECT_TRUE(pair);
  return LedgerSigner{OWNER, std::string(pair->public_key.begin(), pair->public_key.end()),
                      std::string(pair->secret_key.begin(), pair->secret_key.end())};
}

/**
 * A chain of one-second slots, finality 12 s, the series, the vault and the bond switched on with a new network's
 * parameters (the series' least late fee `lateFeeMin`).
 */
ChainConfig chainWithPrograms(uint64_t finalitySeconds = 12, uint32_t lateFeeMin = 100) {
  ChainConfig out = chainWith(1, finalitySeconds);
  out.inForce.programs.enabled = {BuiltIn::SERIES, BuiltIn::BOND, BuiltIn::VAULT}; // ascending
  series::Params seriesParams;
  seriesParams.lateFeeMin = lateFeeMin;
  out.inForce.programs.params.push_back({BuiltIn::SERIES, seriesParams.encode()});
  out.inForce.programs.params.push_back({BuiltIn::VAULT, vault::Params{}.encode()});
  out.inForce.programs.params.push_back({BuiltIn::BOND, bond::Params{}.encode()});
  return out;
}

/** `program` with `terms` as the chain has it once made, holding `held`, its rent paid far ahead. */
ProvenAccount madeAs(uint64_t program, const std::string& terms, uint64_t held = 0) {
  ledger::ProgramAccount account;
  account.program = program;
  account.terms = terms;
  account.capacity = 1 << 12;
  account.held = held;
  if (program == BuiltIn::SERIES) {
    ledger::program::Writer state;
    state.u64(0).u8(0).u64(0);
    account.storage["state"] = state.take();
  }
  ProvenAccount proven;
  proven.block = SLOT;
  proven.slot = SLOT;
  proven.wallet = ledger::Wallet{};
  proven.wallet->mBalances[ledger::AccountIds::ID_GENESIS] = PLENTY;
  proven.attachment = account.ltsToString();
  return proven;
}

/** The account `create` makes as the chain has it once made: its balance all it was funded with. */
ProvenAccount madeBy(const ledger::Ledger::TxProgramCreate& create) {
  ledger::ProgramAccount account;
  account.program = create.program;
  account.terms = create.meta;
  account.onEnd = create.onEnd;
  account.capacity = create.capacity;
  account.held = create.held;
  if (create.program == BuiltIn::SERIES) {
    ledger::program::Writer state;
    state.u64(0).u8(0).u64(0);
    account.storage["state"] = state.take();
  }
  ProvenAccount proven;
  proven.block = SLOT;
  proven.slot = SLOT;
  proven.wallet = ledger::Wallet{};
  proven.wallet->mBalances[ledger::AccountIds::ID_GENESIS] = static_cast<int64_t>(create.amount);
  proven.attachment = account.ltsToString();
  return proven;
}

class SetupStepsTest : public ::testing::Test {
protected:
  TestChain chain{SLOT + 10};
  ScriptedView view{chain};
  LedgerSigner signer = signerOf('\x5c');
  Person receiptKey = person('\x55');
  std::filesystem::path path =
      std::filesystem::temp_directory_path() /
      (std::string("pp_bank_setup_") + ::testing::UnitTest::GetInstance()->current_test_info()->name() + ".sqlite");
  std::unique_ptr<Bank> bank;
  SetupTerms terms;

  void SetUp() override {
    removeFiles();
    terms.ledgerAccount = OWNER;
    terms.series = ID_SERIES;
    terms.vault = ID_VAULT;
    terms.bond = ID_BOND;
    terms.startSlot = 10'000;
    terms.periodSlots = 3'600;
    terms.deadlineSlots = 1'000;
    terms.graceSlots = 86'400;
    terms.kept = 16;
    terms.clock = SlotClock{0, 1000};
    terms.leastDeposit = 100;
    terms.depositsKept = 8;
    terms.payoutsKept = 8;
    terms.receiptKey = receiptKey.publicKey;
    terms.stake = 50'000;
    terms.rentWeeks = 4;

    view.state.tip = SLOT;
    view.state.finalized = SLOT - 5;
    view.chainConfig = chainWithPrograms();
    ProvenAccount owner = keyedBy(signer.publicKey);
    owner.block = SLOT;
    owner.slot = SLOT;
    owner.wallet->mBalances[ledger::AccountIds::ID_GENESIS] = PLENTY;
    view.accounts[OWNER] = owner;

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

  RecordRules rules() {
    auto r = recordRulesOf(view.chainConfig);
    EXPECT_TRUE(r);
    return r.value();
  }
  SetupMade made() {
    auto m = setupMade(terms, rules());
    EXPECT_TRUE(m) << m.error().message;
    return m.value();
  }

  /** One step: plan, read, apply (its settlements taken as final), send. */
  SetupRead step(ChainSetup& setup) {
    auto read = setup.read(setup.plan(bank->book()), NOW_S);
    EXPECT_TRUE(read) << read.error().message;
    auto toSend = ChainSetup::apply(*bank, read.value());
    EXPECT_TRUE(toSend) << toSend.error().message;
    setup.send(toSend.value());
    return read.value();
  }

  /** What a sent record makes. */
  ledger::Ledger::TxProgramCreate createIn(const std::string& packed) {
    auto record = ledger::utl::binaryUnpack<ledger::Ledger::Record>(packed);
    EXPECT_TRUE(record);
    auto typed = record.value().decode();
    EXPECT_TRUE(typed);
    return std::get<ledger::Ledger::TxProgramCreate>(typed.value());
  }

  size_t pendingSetups() {
    size_t n = 0;
    for (const auto& [id, record] : bank->book().pendingRecords()) {
      n += record.kind == RecordKind::Setup ? 1 : 0;
    }
    return n;
  }
};

TEST_F(SetupStepsTest, TheLedgerAccountComesFirstKeyedByTheLedgerKeyAlone) {
  view.accounts.erase(OWNER);
  ChainSetup setup(view, terms, signer, chain.at(0).hash);
  SetupRead read = step(setup);
  EXPECT_NE(read.waits.find("is not on the chain"), std::string::npos) << read.waits;
  EXPECT_FALSE(read.built);

  view.accounts[OWNER] = keyedBy(signerOf('\x5d').publicKey);
  read = step(setup);
  EXPECT_NE(read.stop.find("not keyed by the bank's ledger key alone"), std::string::npos) << read.stop;
  EXPECT_TRUE(view.sent.empty());
}

TEST_F(SetupStepsTest, ASlotScaleNotTheChainsStopsTheSetupBeforeAnythingIsMade) {
  for (const SlotClock other : {SlotClock{0, 2000}, SlotClock{1000, 1000}, SlotClock{0, 0}}) {
    SetupTerms wrong = terms;
    wrong.clock = other;
    ChainSetup setup(view, wrong, signer, chain.at(0).hash);
    const SetupRead read = step(setup);
    EXPECT_NE(read.stop.find("is not the chain's"), std::string::npos) << read.stop;
    EXPECT_FALSE(read.built);
  }
  EXPECT_TRUE(view.sent.empty());
  EXPECT_EQ(pendingSetups(), 0u);
}

TEST_F(SetupStepsTest, TheSeriesFirstFundedThroughItsRentAndSentUntilItIsFinal) {
  ChainSetup setup(view, terms, signer, chain.at(0).hash);
  SetupRead read = step(setup);
  ASSERT_TRUE(read.built) << read.stop << read.waits;
  EXPECT_EQ(read.built->account, ID_SERIES);
  EXPECT_EQ(pendingSetups(), 1u);
  ASSERT_EQ(view.sent.size(), 1u);
  const std::string bytes = view.sent.front();

  // Not in a block yet: the same bytes again, nothing new built.
  read = step(setup);
  EXPECT_FALSE(read.built);
  EXPECT_NE(read.waits.find("not in a block yet"), std::string::npos) << read.waits;
  ASSERT_EQ(view.sent.size(), 2u);
  EXPECT_EQ(view.sent.back(), bytes);

  // In a block, not a final one: settled (once final, by the caller's UntilFinal), the vault waits.
  view.accounts[ID_SERIES] = madeAs(BuiltIn::SERIES, made().series.encode());
  view.accounts[ID_SERIES].block = SLOT;
  read = step(setup);
  ASSERT_EQ(read.settle.size(), 1u);
  EXPECT_EQ(read.settle.front().outcome, SettledEffect::Outcome::Included);
  EXPECT_FALSE(read.built);
  EXPECT_NE(read.waits.find("not a final one yet"), std::string::npos) << read.waits;

  // Its record in a final block: the vault's turn.
  read = step(setup);
  ASSERT_TRUE(read.built) << read.stop << read.waits;
  EXPECT_EQ(read.built->account, ID_VAULT);
}

TEST_F(SetupStepsTest, TheBondLastTheFollowerStartingAtTheFinalBlockBeforeItsFirstSend) {
  terms.rentWeeks = 0; // funded through the series' windows alone
  view.state.tip = SLOT + 10;
  view.state.finalized = SLOT + 5; // every account read in a final block
  ChainSetup setup(view, terms, signer, chain.at(0).hash);
  // The series and the vault as made, holding only what the setup funded them with: the bond's own check that both
  // pay their rent through the series' windows is then the setup's funding checked.
  for (const uint64_t id : {ID_SERIES, ID_VAULT}) {
    SetupRead read = step(setup);
    ASSERT_TRUE(read.built) << read.stop << read.waits;
    EXPECT_EQ(read.built->account, id);
    EXPECT_FALSE(read.followFrom);
    view.accounts[id] = madeBy(createIn(view.sent.back()));
    EXPECT_EQ(step(setup).settle.size(), 1u);
  }
  SetupRead read = step(setup);
  ASSERT_TRUE(read.built) << read.stop << read.waits;
  EXPECT_EQ(read.built->account, ID_BOND);
  const auto create = createIn(view.sent.back());
  EXPECT_EQ(create.held, terms.stake);
  EXPECT_GT(create.amount, terms.stake);
  ASSERT_TRUE(read.followFrom);
  EXPECT_EQ(read.followFrom->height, SLOT + 5);
  EXPECT_EQ(read.followFrom->hash, chain.at(SLOT + 5).hash);
  ASSERT_TRUE(bank->book().followed());
  EXPECT_EQ(bank->book().followed()->first, SLOT + 5u);
  EXPECT_FALSE(read.done);

  view.accounts[ID_BOND] = madeBy(create);
  read = step(setup);
  EXPECT_EQ(read.settle.size(), 1u);
  read = step(setup);
  EXPECT_TRUE(read.done) << read.waits << read.stop;
  EXPECT_TRUE(read.waits.empty());
  EXPECT_EQ(pendingSetups(), 0u);
}

TEST_F(SetupStepsTest, AccountsMadeWithoutTheSetupInAFinalBlockCountAsMade) {
  view.state.tip = SLOT + 10;
  view.state.finalized = SLOT + 5;
  view.accounts[ID_SERIES] = madeAs(BuiltIn::SERIES, made().series.encode());
  view.accounts[ID_VAULT] = madeAs(BuiltIn::VAULT, made().vault.encode());
  ChainSetup setup(view, terms, signer, chain.at(0).hash);
  SetupRead read = step(setup);
  ASSERT_TRUE(read.built) << read.stop << read.waits;
  EXPECT_EQ(read.built->account, ID_BOND);
}

TEST_F(SetupStepsTest, ALedgerAccountShortOfTheCostWaitsForATopUp) {
  view.accounts[OWNER].wallet->mBalances[ledger::AccountIds::ID_GENESIS] = 10;
  ChainSetup setup(view, terms, signer, chain.at(0).hash);
  SetupRead read = step(setup);
  EXPECT_FALSE(read.built);
  EXPECT_NE(read.waits.find("top it up"), std::string::npos) << read.waits;
  EXPECT_EQ(pendingSetups(), 0u);
  EXPECT_TRUE(view.sent.empty());
}

TEST_F(SetupStepsTest, ARecordDeadIsBuiltAgain) {
  ChainSetup setup(view, terms, signer, chain.at(0).hash);
  ASSERT_TRUE(step(setup).built);
  const uint64_t id = bank->book().pendingRecords().begin()->first;
  // A block past its window (an hour on, 1 s slots), the series not in it; still before the series' start.
  view.accounts[OWNER].slot = 5'000;
  view.accounts[ID_SERIES].slot = 5'000;
  view.accounts[ID_SERIES].block = SLOT;
  SetupRead read = step(setup);
  ASSERT_EQ(read.settle.size(), 1u);
  EXPECT_EQ(read.settle.front().outcome, SettledEffect::Outcome::Dead);
  EXPECT_EQ(pendingSetups(), 0u);
  read = step(setup);
  ASSERT_TRUE(read.built) << read.stop << read.waits;
  EXPECT_EQ(read.built->record.id, id);
  EXPECT_EQ(pendingSetups(), 1u);
}

TEST_F(SetupStepsTest, AVaultLargerThanTheNetworkLetsAnAccountBeIsAStop) {
  view.state.tip = SLOT + 10;
  view.state.finalized = SLOT + 5;
  view.chainConfig.inForce.maxCustomMetaSize = 10'000; // the series fits; the vault's rings at 4096 don't
  terms.depositsKept = terms.payoutsKept = 4'096;
  view.accounts[ID_SERIES] = madeAs(BuiltIn::SERIES, made().series.encode());
  ChainSetup setup(view, terms, signer, chain.at(0).hash);
  SetupRead read = step(setup);
  EXPECT_NE(read.stop.find("the chain would refuse it"), std::string::npos) << read.stop << read.waits;
  EXPECT_NE(read.stop.find("setup.deposits_kept and setup.payouts_kept"), std::string::npos) << read.stop;
  EXPECT_FALSE(read.built);
}

TEST_F(SetupStepsTest, ProgramsOffOnTheNetworkAreAStopNotARecordRefusedForEver) {
  view.chainConfig.inForce.programs.enabled.clear();
  ChainSetup setup(view, terms, signer, chain.at(0).hash);
  SetupRead read = step(setup);
  EXPECT_NE(read.stop.find("programs are not on this network"), std::string::npos) << read.stop;

  view.chainConfig.inForce.programs.enabled = {BuiltIn::SERIES, BuiltIn::BOND, BuiltIn::VAULT};
  view.chainConfig.inForce.programs.closed = {BuiltIn::VAULT};
  read = step(setup);
  EXPECT_NE(read.stop.find("take no new accounts"), std::string::npos) << read.stop;
  EXPECT_TRUE(view.sent.empty());
}

// Switched on by an update not in force yet (its epoch has come by the clock, no block in it yet): a wait, not a stop.
// Switched off by one pending: a stop, as the update will refuse it.
TEST_F(SetupStepsTest, ProgramsOnInAPendingConfigAreAWaitOffInOneAStop) {
  ledger::BlockChainConfig on = view.chainConfig.inForce;
  view.chainConfig.inForce.programs.enabled.clear();
  view.chainConfig.pending = ledger::PendingChainConfig{9, on};
  ChainSetup setup(view, terms, signer, chain.at(0).hash);
  SetupRead read = step(setup);
  EXPECT_TRUE(read.stop.empty()) << read.stop;
  EXPECT_EQ(read.waits,
            "the setup waits for the config pending: programs are not on this network, or take no new "
            "accounts (program 65537) in the one in force");
  EXPECT_TRUE(view.sent.empty());

  view.chainConfig.pending->config.programs.enabled.clear();
  view.chainConfig.inForce = on;
  read = step(setup);
  EXPECT_NE(read.stop.find("programs are not on this network"), std::string::npos) << read.stop;
  EXPECT_TRUE(view.sent.empty());
}

TEST_F(SetupStepsTest, TheSeriesMadeStaysTheBanksWhenTheNetworksBoundsChange) {
  // Made with the late fee the network's least then (100); the network's least rises to 200 before the next run.
  view.state.tip = SLOT + 10;
  view.state.finalized = SLOT + 5;
  const series::Terms then = made().series;
  ASSERT_EQ(then.lateFee, 100u);
  view.accounts[ID_SERIES] = madeAs(BuiltIn::SERIES, then.encode());
  view.chainConfig = chainWithPrograms(12, 200);
  ASSERT_EQ(made().series.lateFee, 200u) << "made again today, it would differ";
  ChainSetup setup(view, terms, signer, chain.at(0).hash);
  SetupRead read = step(setup);
  ASSERT_TRUE(read.built) << read.stop << read.waits;
  EXPECT_EQ(read.built->account, ID_VAULT);
  auto vaultTerms = vault::Terms::decode(createIn(view.sent.back()).meta);
  ASSERT_TRUE(vaultTerms);
  EXPECT_EQ(vaultTerms->seriesTerms, series::termsHash(then.encode())) << "made for the series as it is";

  // A series the configuration names otherwise is still another's.
  terms.lateFee = 150;
  ChainSetup other(view, terms, signer, chain.at(0).hash);
  EXPECT_NE(step(other).stop.find("configure another id"), std::string::npos);
}

// From review: a bond found made with the configured terms but another stake is a stop naming setup.stake, not the
// bond taken as the configuration's.
TEST_F(SetupStepsTest, ABondFoundHoldingAnotherStakeIsAStop) {
  view.state.tip = SLOT + 10;
  view.state.finalized = SLOT + 5;
  view.accounts[ID_SERIES] = madeAs(BuiltIn::SERIES, made().series.encode());
  view.accounts[ID_VAULT] = madeAs(BuiltIn::VAULT, made().vault.encode());
  view.accounts[ID_BOND] = madeAs(BuiltIn::BOND, made().bond.encode(), terms.stake / 2);
  ChainSetup setup(view, terms, signer, chain.at(0).hash);
  SetupRead read = step(setup);
  EXPECT_NE(read.stop.find("not setup.stake"), std::string::npos) << read.stop;
  EXPECT_FALSE(read.done);
  EXPECT_TRUE(view.sent.empty());

  view.accounts[ID_BOND] = madeAs(BuiltIn::BOND, made().bond.encode(), terms.stake);
  ChainSetup again(view, terms, signer, chain.at(0).hash);
  read = step(again);
  EXPECT_TRUE(read.stop.empty()) << read.stop;

  // Slashed, its held is what the slash left: no longer the setup's to compare.
  ProvenAccount slashed = madeAs(BuiltIn::BOND, made().bond.encode(), terms.stake / 2);
  ledger::ProgramAccount account;
  ASSERT_TRUE(account.ltsFromString(slashed.attachment));
  bond::State state;
  state.status = bond::Status::Slashed;
  account.storage["state"] = state.encode();
  slashed.attachment = account.ltsToString();
  view.accounts[ID_BOND] = slashed;
  ChainSetup later(view, terms, signer, chain.at(0).hash);
  read = step(later);
  EXPECT_EQ(read.stop.find("not setup.stake"), std::string::npos) << read.stop;
}

// From review: a bond made with the configured terms whose state does not read can't be judged; a stop, not a pass.
TEST_F(SetupStepsTest, ABondFoundWithAStateThatDoesNotReadIsAStop) {
  view.state.tip = SLOT + 10;
  view.state.finalized = SLOT + 5;
  view.accounts[ID_SERIES] = madeAs(BuiltIn::SERIES, made().series.encode());
  view.accounts[ID_VAULT] = madeAs(BuiltIn::VAULT, made().vault.encode());
  ProvenAccount unread = madeAs(BuiltIn::BOND, made().bond.encode(), terms.stake);
  ledger::ProgramAccount account;
  ASSERT_TRUE(account.ltsFromString(unread.attachment));
  account.storage["state"] = "not a bond's state";
  unread.attachment = account.ltsToString();
  view.accounts[ID_BOND] = unread;
  ChainSetup setup(view, terms, signer, chain.at(0).hash);
  const SetupRead read = step(setup);
  EXPECT_NE(read.stop.find("its state does not read"), std::string::npos) << read.stop;
  EXPECT_FALSE(read.done);
  EXPECT_TRUE(view.sent.empty());
}

TEST_F(SetupStepsTest, AnIdTakenIsAStop) {
  view.accounts[ID_SERIES] = madeAs(BuiltIn::VAULT, made().vault.encode());
  ChainSetup setup(view, terms, signer, chain.at(0).hash);
  SetupRead read = step(setup);
  EXPECT_NE(read.stop.find("configure another id"), std::string::npos) << read.stop;
  EXPECT_FALSE(read.built);
  EXPECT_TRUE(view.sent.empty());
}

TEST_F(SetupStepsTest, TermsTheChainWouldRefuseOrWithNoRoomForFinalityAreAStop) {
  terms.deadlineSlots = 0;
  terms.periodSlots = 30; // under twice the finality and a window
  ChainSetup tight(view, terms, signer, chain.at(0).hash);
  SetupRead read = step(tight);
  EXPECT_NE(read.stop.find("no room for finality"), std::string::npos) << read.stop;

  terms.periodSlots = 3'600;
  terms.deadlineSlots = 1'000;
  terms.graceSlots = 10; // under the network's least grace
  ChainSetup refused(view, terms, signer, chain.at(0).hash);
  read = step(refused);
  EXPECT_NE(read.stop.find("the chain would refuse it"), std::string::npos) << read.stop;
  EXPECT_TRUE(view.sent.empty());
}

} // namespace
