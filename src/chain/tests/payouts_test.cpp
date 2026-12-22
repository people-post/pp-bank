// The payouts (projects/ledger DESIGN § 2, "Payouts, step by step") over a scripted chain and a real bank: a withdrawal
// waits for its period's commitment, is proposed by its statement, journaled before the first send and sent again as
// the same bytes, and held once the vault holds its debit, whoever sent it; every payout the vault owes is paid once
// payable, a return's alike; and a withdrawal whose period left the series' ring is a stop.

#include "TestBank.h"
#include "TestChain.h"

#include "bank/chain/Payouts.h"
#include "bank/chain/programs/Vault.h"
#include "bank/contract/Calls.h"

#include "crypto/MlDsa.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/ledger/AccountIds.h"
#include "ledger/program/Owner.h"
#include "ledger/program/Statement.h"

#include <gtest/gtest.h>

#include <filesystem>

using namespace pp;
using namespace pp::bank::chain;
using namespace pp::bank::chain::test_chain;
using namespace pp::bank::engine;
using namespace pp::bank::engine::test_bank;
namespace series = pp::ledger::program::series;
namespace vault = pp::ledger::program::vault;
using pp::bank::contract::DepositRefFields;
using pp::bank::contract::OpenFields;
using pp::bank::contract::WithdrawFields;

namespace {

const std::string AUDIENCE = "12D3KooWBank";
constexpr int64_t IN_0 = 50'000;
constexpr int64_t NOW_S = 150;
constexpr uint64_t CHECK_WINDOW = 10;

LedgerSigner ledgerSigner() {
  auto pair = crypto::MlDsa::GenerateKeyPairFromSeed(crypto::ByteVector(32, 0x5c));
  EXPECT_TRUE(pair);
  return LedgerSigner{LEDGER_ACCOUNT, std::string(pair->public_key.begin(), pair->public_key.end()),
                      std::string(pair->secret_key.begin(), pair->secret_key.end())};
}

class PayoutsTest : public ::testing::Test {
protected:
  TestChain chain{1};
  ScriptedView view{chain};
  Person receiptKey = person('\x55');
  Person alice = person('\x21');
  std::filesystem::path path =
      std::filesystem::temp_directory_path() /
      (std::string("pp_bank_payouts_") + ::testing::UnitTest::GetInstance()->current_test_info()->name() + ".sqlite");
  std::unique_ptr<Bank> bank;
  Payouts payouts{view, VAULT, ledgerSigner(), std::string(32, '\x01')};
  /** The withdrawal: its entry, its entry's hash and its debit. */
  uint64_t seq{0};
  std::string entryHash;
  std::string debit;

  struct Step {
    PayoutsRead read;
    std::vector<std::string> sent;
  };

  void SetUp() override {
    removeFiles();
    view.accounts[ledger::AccountIds::ID_GENESIS] = genesisWith(1, 12);
    view.accounts[BOND] = bondWith(50'000, CHECK_WINDOW);
    view.accounts[1234] = keyedBy("destination");
    view.accounts[901] = keyedBy("sender");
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
    ASSERT_EQ(send(OpenFields{std::string(1, '\x01') + alice.publicKey, filled('\x31'), ""}).status, 200);
    ASSERT_EQ(send(DepositRefFields{filled('\x61')}).status, 200);
    const std::string ref = ledger::program::owned::depositReference(alice.id.bytes(), filled('\x61'));
    ASSERT_TRUE(bank->depositSeen(SeenDeposit{0, 900, 10, ref, 700}, IN_0));
    // Alice withdraws 500 to account 1234, the fee 3.
    OwnedLeaf leaf = bank->book().account(alice.id)->leaf;
    leaf.bringTo(0);
    const auto answer = send(WithdrawFields{
        "w", 500, 1234, authorize(alice, leaf, 503, ledger::program::owned::payoutPurpose(VAULT, 500, 1234))});
    ASSERT_EQ(answer.status, 200) << answer.json;
    ASSERT_EQ(bank->book().owedPayouts().size(), 1u);
    const OwedPayout& owed = bank->book().owedPayouts().front();
    seq = owed.seq;
    entryHash = owed.entryHash;
    auto d = programs::debitOf(owed);
    ASSERT_TRUE(d);
    debit = d.value();
    vaultAt(140, {});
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
  Answer send(pp::bank::contract::CallFields fields) {
    SignedCall c{AUDIENCE, alice.id, std::move(fields), IN_0};
    EXPECT_TRUE(c.sign(alice.secretKey));
    return bank->handle(pp::bank::contract::nameOf(c.call()), c.toJson(), IN_0);
  }
  void vaultAt(uint64_t slot, std::vector<vault::Payout> paid, vault::Phase phase = vault::Phase::Open) {
    view.accounts[VAULT] =
        vaultOf(VaultSpec{{vault::Deposit{900, 700, 0, 10, std::string(32, 'r')}}, slot, 16, 1000, paid, phase});
  }
  /** The series with period 0 committed at `slot` (its commitment covering the withdrawal) when `next` is past it. */
  void seriesAt(uint64_t next, std::vector<series::Kept> kept, uint64_t slot) {
    view.accounts[TEST_SERIES] = seriesWith(seriesTerms(VAULT), next, kept, slot);
  }
  series::Kept periodZero(uint64_t slot) {
    return series::Kept{0, std::string(32, '\x0e'), 700, 1, bank->book().headSeq() * 16, 1, slot, slot};
  }
  vault::Payout withdrawal(vault::PayoutStatus status) { return vault::Payout{status, 500, 1234, debit, 0, 0}; }
  Step step(int64_t nowS = NOW_S) {
    Step out;
    const PayoutsPlan plan = Payouts::plan(bank->book());
    auto read = payouts.read(plan, nowS);
    EXPECT_TRUE(read) << read.error().message;
    if (!read) {
      return out;
    }
    out.read = read.value();
    auto toSend = Payouts::apply(*bank, out.read);
    EXPECT_TRUE(toSend) << toSend.error().message;
    for (const auto& record : toSend.value()) {
      out.sent.push_back(record.bytes);
    }
    payouts.send(toSend.value());
    return out;
  }
  static ledger::Ledger::TxProgramCall callIn(const std::string& packed) {
    auto record = ledger::utl::binaryUnpack<ledger::Ledger::Record>(packed);
    EXPECT_TRUE(record);
    auto typed = record.value().decode();
    EXPECT_TRUE(typed);
    return std::get<ledger::Ledger::TxProgramCall>(typed.value());
  }
};

TEST_F(PayoutsTest, AWithdrawalIsProposedOnceCommittedThenHeldThenPaid) {
  EXPECT_EQ(step().read.waits, "withdrawal " + std::to_string(seq) + " waits for its period's commitment");
  EXPECT_TRUE(view.sent.empty());

  // Period 0 committed: the withdrawal goes out with its statement as the proof.
  seriesAt(1, {periodZero(145)}, 150);
  vaultAt(150, {});
  const auto first = step();
  ASSERT_EQ(first.sent.size(), 1u);
  const auto call = callIn(first.sent[0]);
  EXPECT_EQ(call.toWalletId, VAULT);
  EXPECT_EQ(call.method, vault::M_WITHDRAW);
  auto args = vault::WithdrawArgs::decode(call.meta);
  ASSERT_TRUE(args) << args.error().message;
  EXPECT_EQ(args.value().amount, 500u);
  EXPECT_EQ(args.value().destination, 1234u);
  EXPECT_EQ(args.value().proof, vault::WithdrawArgs::Proof::Statement);
  EXPECT_TRUE(args.value().statement.verify(receiptKey.publicKey)) << "signed by the receipt key, one of the bond's";
  EXPECT_EQ(args.value().other, entryHash);
  EXPECT_EQ(args.value().owner.publicKey, alice.publicKey);
  EXPECT_EQ(args.value().owner.ids.keyFor(args.value().owner.salt), args.value().owner.authorization.key);
  EXPECT_EQ(ledger::program::Leaf::leafStatementHash(args.value().owner.authorization.key, args.value().leafAmount,
                                                     args.value().owner.authorization.debitedAfter(),
                                                     args.value().owner.authorization.id(), args.value().other),
            args.value().statement.contentHash)
      << "the statement names the leaf as lowered by it";
  EXPECT_EQ(bank->book().pendingRecords().begin()->second.id, recordId(RecordKind::Payout, debit));

  EXPECT_EQ(step().sent, first.sent) << "the same bytes again";

  // The vault holds it: withdrawn, the record in a block; not payable inside the check window.
  vaultAt(155, {withdrawal(vault::PayoutStatus::Owed)});
  const auto held = step();
  ASSERT_EQ(held.read.withdrawn.size(), 1u);
  EXPECT_EQ(held.read.withdrawn[0].payout, 0u);
  ASSERT_EQ(held.read.settle.size(), 1u);
  EXPECT_EQ(held.read.settle[0].outcome, SettledEffect::Outcome::Included);
  EXPECT_TRUE(bank->book().owedPayouts().empty());
  EXPECT_EQ(bank->book().withdrawn().at(seq), 0u);
  EXPECT_TRUE(held.sent.empty()) << "145 + 10 is not past";

  // Past the check window it is paid; once paid, the pay settles.
  vaultAt(156, {withdrawal(vault::PayoutStatus::Owed)});
  const auto paying = step();
  ASSERT_EQ(paying.sent.size(), 1u);
  EXPECT_EQ(callIn(paying.sent[0]).method, vault::M_PAY);
  EXPECT_EQ(vault::PayArgs::decode(callIn(paying.sent[0]).meta).value().payout, 0u);
  vaultAt(170, {withdrawal(vault::PayoutStatus::Paid)});
  const auto paid = step();
  ASSERT_EQ(paid.read.settle.size(), 1u);
  EXPECT_EQ(paid.read.settle[0].outcome, SettledEffect::Outcome::Included);
  EXPECT_TRUE(bank->book().pendingRecords().empty());
  EXPECT_TRUE(paid.sent.empty());
}

TEST_F(PayoutsTest, ItsOwnerMayWithdrawItWithTheReceipt) {
  seriesAt(1, {periodZero(145)}, 150);
  vaultAt(150, {withdrawal(vault::PayoutStatus::Owed)});
  const auto held = step();
  ASSERT_EQ(held.read.withdrawn.size(), 1u);
  EXPECT_TRUE(held.read.settle.empty()) << "no record of the bank's";
  EXPECT_TRUE(bank->book().owedPayouts().empty());
  EXPECT_TRUE(held.sent.empty());
}

TEST_F(PayoutsTest, EveryPayoutOwedIsPaidOncePayableAReturnsAlike) {
  seriesAt(1, {periodZero(145)}, 150);
  const vault::Payout back{vault::PayoutStatus::Owed, 300, 901, std::string(32, '\0'), 0, 1};
  // A timely challenge open at period 0 holds every payout of it.
  view.accounts[BOND] = bondWith(50'000, CHECK_WINDOW, {0});
  vaultAt(200, {withdrawal(vault::PayoutStatus::Owed), back});
  EXPECT_TRUE(step().sent.empty());

  view.accounts[BOND] = bondWith(50'000, CHECK_WINDOW);
  const auto paying = step();
  ASSERT_EQ(paying.sent.size(), 2u);
  EXPECT_EQ(vault::PayArgs::decode(callIn(paying.sent[0]).meta).value().payout, 0u);
  EXPECT_EQ(vault::PayArgs::decode(callIn(paying.sent[1]).meta).value().payout, 1u);
}

TEST_F(PayoutsTest, ADrainedVaultPaysWhatItStillOwes) {
  vaultAt(150, {vault::Payout{vault::PayoutStatus::Owed, 300, 901, std::string(32, '\0'), 9, 1}},
          vault::Phase::Drained);
  const auto paying = step();
  EXPECT_EQ(paying.read.waits, "withdrawal " + std::to_string(seq) + " waits: the vault was drained or closed");
  ASSERT_EQ(paying.sent.size(), 1u) << "every window has passed";
}

TEST_F(PayoutsTest, AWithdrawalWhosePeriodLeftTheRingIsAStop) {
  // A series keeping one commitment: period 1's, its floor past the withdrawal's statement.
  series::Kept one = periodZero(145);
  one.period = 1;
  one.lastSequence = seq * 16 + 100;
  series::Terms terms = seriesTerms(VAULT);
  terms.kept = 1;
  auto proven = seriesWith(terms, 2, {one}, 150);
  ledger::ProgramAccount account;
  ASSERT_TRUE(account.ltsFromString(proven.attachment));
  ledger::program::Writer state;
  state.u64(2).u8(0).u64(seq * 16 + 50);
  account.storage["state"] = state.take();
  proven.attachment = account.ltsToString();
  view.accounts[TEST_SERIES] = proven;
  vaultAt(150, {});
  const auto stopped = step();
  EXPECT_EQ(stopped.read.stop,
            "withdrawal " + std::to_string(seq) + "'s period left the series' ring before the vault held it");
  EXPECT_TRUE(stopped.sent.empty());
}

} // namespace

TEST_F(PayoutsTest, AWithdrawalWaitsWhileTheBondIsNotOpen) {
  seriesAt(1, {periodZero(145)}, 150);
  vaultAt(150, {});
  auto proven = bondWith(50'000, CHECK_WINDOW);
  ledger::ProgramAccount account;
  ASSERT_TRUE(account.ltsFromString(proven.attachment));
  ledger::program::bond::State slashed;
  slashed.status = ledger::program::bond::Status::Slashed;
  account.storage["state"] = slashed.encode();
  proven.attachment = account.ltsToString();
  view.accounts[BOND] = proven;
  const auto waiting = step();
  EXPECT_EQ(waiting.read.waits, "withdrawal " + std::to_string(seq) + " waits: the bond is not open");
  EXPECT_TRUE(waiting.sent.empty());
}

TEST_F(PayoutsTest, APayTheVaultWouldRefuseWaitsUnbuilt) {
  const vault::Payout back{vault::PayoutStatus::Owed, 300, 901, std::string(32, '\0'), 9, 1};
  vaultAt(150, {back}, vault::Phase::Drained);
  view.accounts.erase(901);
  auto gone = step();
  EXPECT_EQ(gone.read.waits, "payout 0 waits: its destination 901 is not on the ledger, until its owner redirects it");
  EXPECT_TRUE(gone.sent.empty());

  view.accounts[901] = keyedBy("sender");
  view.accounts[VAULT] = vaultOf(
      VaultSpec{{vault::Deposit{900, 700, 0, 10, std::string(32, 'r')}}, 150, 16, 200, {back}, vault::Phase::Drained});
  auto short_ = step();
  EXPECT_EQ(short_.read.waits, "payout 0 waits: the vault holds 200, less than its 300");
  EXPECT_TRUE(short_.sent.empty());
}

TEST_F(PayoutsTest, PaysThatDieUnpaidStopAfterAFewForTheOperator) {
  vaultAt(150, {vault::Payout{vault::PayoutStatus::Owed, 300, 901, std::string(32, '\0'), 9, 1}},
          vault::Phase::Drained);
  for (uint32_t n = 0; n < Payouts::MAX_PAYS_UNPAID; ++n) {
    const auto built = step(NOW_S + n * 100'000);
    ASSERT_EQ(built.read.built.size(), 1u) << n;
    // Its window past with the payout still owed: dead, settled at once here (the link waits for it to be final).
    const int64_t until = bank->book().pendingRecords().begin()->second.untilSec;
    vaultAt(static_cast<uint64_t>(until) + 1,
            {vault::Payout{vault::PayoutStatus::Owed, 300, 901, std::string(32, '\0'), 9, 1}}, vault::Phase::Drained);
    const auto dead = step(until + 10);
    ASSERT_EQ(dead.read.settle.size(), 1u);
    EXPECT_EQ(dead.read.settle[0].outcome, SettledEffect::Outcome::Dead);
  }
  const auto stopped = step(NOW_S + 1'000'000);
  EXPECT_TRUE(stopped.read.built.empty());
  EXPECT_EQ(stopped.read.waits, "payout 0: 3 records went unpaid; the operator looks, then restarts");
}
