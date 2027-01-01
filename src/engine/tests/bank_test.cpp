#include "TestBank.h"

#include "bank/contract/Encoding.h"
#include "bank/engine/Bank.h"
#include "bank/engine/Standby.h"

#include "common/ValueJson.h"

#include <gtest/gtest.h>

#include <filesystem>

using namespace pp;
using namespace pp::bank::engine;
using namespace pp::bank::engine::test_bank;
using pp::bank::contract::base64Url;
using pp::bank::contract::DepositRefFields;
using pp::bank::contract::fromBase64Url;
using pp::bank::contract::OpenFields;
using pp::bank::contract::TransferFields;

namespace {

constexpr int64_t NOW = 20'000;
const std::string AUDIENCE = "12D3KooWBank";

class BankTest : public ::testing::Test {
protected:
  Person receiptKey = person('\x55');
  Person alice = person('\x21');
  Person bob = person('\x22');
  /** One file per test: ctest runs the tests as parallel processes. */
  std::filesystem::path path =
      std::filesystem::temp_directory_path() /
      (std::string("pp_bank_") + ::testing::UnitTest::GetInstance()->current_test_info()->name() + ".sqlite");
  std::unique_ptr<Bank> bank;
  /** The book closes its periods by the chain (phase 3). */
  bool closesByChain{false};

  void SetUp() override {
    removeFiles();
    ASSERT_NO_FATAL_FAILURE(reopen());
    ASSERT_EQ(send(alice, OpenFields{typed(alice), filled('\x31'), ""}).status, 200);
    ASSERT_EQ(send(bob, OpenFields{typed(bob), filled('\x32'), ""}).status, 200);
    ASSERT_TRUE(bank->deposit(alice.id, 1, 1000, NOW));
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

  void reopen() {
    bank.reset();
    auto journal = Journal::open(path.string());
    ASSERT_TRUE(journal);
    BankConfig config;
    config.audience = AUDIENCE;
    config.receiptPublicKey = receiptKey.publicKey;
    config.receiptSecretKey = receiptKey.secretKey;
    config.network = "testnet";
    auto opened = Bank::open(config, makeBook(SERIES, closesByChain), std::move(journal.value()));
    ASSERT_TRUE(opened) << opened.error().message;
    bank = std::move(opened.value());
  }

  static std::string typed(const Person& who) { return std::string(1, '\x01') + who.publicKey; }

  SignedCall signedBy(const Person& who, CallFields fields, int64_t at = NOW) {
    SignedCall c{AUDIENCE, who.id, std::move(fields), at};
    EXPECT_TRUE(c.sign(who.secretKey));
    return c;
  }

  Answer send(const Person& who, CallFields fields, int64_t at = NOW) {
    const auto c = signedBy(who, std::move(fields), at);
    return bank->handle(pp::bank::contract::nameOf(c.call()), c.toJson(), NOW);
  }

  TransferFields transfer(uint64_t credited, char nonce = '\x61') {
    OwnedLeaf leaf = bank->book().account(alice.id)->leaf;
    leaf.bringTo(0);
    return TransferFields{
        "t", bob.id, credited, filled(nonce),
        authorize(alice, leaf, credited + 2, owned::creditPurposeToClaim(bob.id.bytes(), credited, filled(nonce)))};
  }

  static common::Object json(const Answer& answer) {
    auto parsed = common::ParseObject(answer.json);
    EXPECT_TRUE(parsed) << answer.json;
    return parsed ? parsed.value() : common::Object();
  }

  static std::string error(const Answer& answer) { return json(answer).getString("error").value_or(""); }
};

} // namespace

TEST_F(BankTest, DescribeAndOpen) {
  const auto d = json(bank->handle("describe", "{}", NOW));
  EXPECT_EQ(d.getString("audience"), AUDIENCE);
  EXPECT_EQ(d.getString("series"), "7");
  EXPECT_EQ(d.getObject("fees")->getString("transfer"), "2");
  EXPECT_EQ(d.getString("hold_max_slots"), "2592000") << "30 days of 1 s slots";
  const auto again = json(send(alice, OpenFields{typed(alice), filled('\x31'), ""}));
  EXPECT_EQ(again.getString("account"), alice.id.text());
  EXPECT_EQ(again.getString("period"), "0");
  EXPECT_EQ(error(send(alice, OpenFields{typed(alice), filled('\x39'), ""})), "key_reused");
  EXPECT_EQ(bank->handle("settle", "{}", NOW).status, 400);
}

TEST_F(BankTest, ADepositReferenceIsKeptAcrossAStart) {
  EXPECT_EQ(json(bank->handle("describe", "{}", NOW)).getString("open_refs"), "4");
  const auto answer = send(alice, DepositRefFields{filled('\x61')});
  ASSERT_EQ(answer.status, 200) << answer.json;
  const auto r = json(answer);
  EXPECT_EQ(r.getString("vault"), "9");
  EXPECT_EQ(fromBase64Url(*r.getString("ref_nonce")), filled('\x61'));
  EXPECT_EQ(fromBase64Url(*r.getString("reference")), owned::depositReference(alice.id.bytes(), filled('\x61')));

  ASSERT_NO_FATAL_FAILURE(reopen());
  ASSERT_NE(bank->book().depositRef(*fromBase64Url(*r.getString("reference"))), nullptr) << "journaled";
  EXPECT_EQ(json(send(alice, DepositRefFields{filled('\x61')})).getString("reference"), r.getString("reference"));
}

TEST_F(BankTest, WhileAPeriodClosesEntriesWaitBusy) {
  closesByChain = true;
  ASSERT_NO_FATAL_FAILURE(reopen());
  constexpr int64_t IN_1 = 150'000;
  const auto fields = transfer(100);
  const auto c = signedBy(alice, fields, IN_1);
  const auto answer = bank->handle(pp::bank::contract::nameOf(c.call()), c.toJson(), IN_1);
  EXPECT_EQ(answer.status, 503);
  EXPECT_EQ(error(answer), "busy");
  EXPECT_EQ(json(answer).getString("retry_after_s"), "1");
  // Reads go on.
  EXPECT_EQ(bank->handle("describe", "{}", IN_1).status, 200);
}

TEST_F(BankTest, ATransferAnswersAReceiptTheCallerChecks) {
  const auto fields = transfer(100);
  const auto answer = send(alice, fields);
  ASSERT_EQ(answer.status, 200) << answer.json;
  const auto r = json(answer);
  auto entry = pp::bank::contract::Entry::decode(*fromBase64Url(*r.getString("entry")));
  ASSERT_TRUE(entry);
  const auto* legs = r.getArray("legs");
  ASSERT_TRUE(legs);
  ASSERT_EQ(legs->elements.size(), 1u) << "Alice sees only her own leg";
  const auto* leg = common::asObject(legs->elements.front());
  pp::bank::contract::ReceiptLeg checked{
      static_cast<size_t>(*leg->getIf<int64_t>("index")),
      pp::bank::contract::Leg::decode(*fromBase64Url(*leg->getString("leg"))).value(),
      program::Statement::decode(*fromBase64Url(*leg->getString("statement"))).value()};
  EXPECT_TRUE(pp::bank::contract::checkReceiptLeg(*entry, checked, {receiptKey.publicKey}));

  // The same call signed again answers the same receipt; other fields under the key are refused.
  EXPECT_EQ(send(alice, fields, NOW + 1).json, answer.json);
  EXPECT_EQ(error(send(alice, transfer(100, '\x62'))), "key_reused");

  const auto b = json(send(bob, pp::bank::contract::BalanceFields{}));
  EXPECT_EQ(b.getString("available"), "100");
  const auto s = json(send(bob, pp::bank::contract::StatementFields{0, 10}));
  ASSERT_EQ(s.getArray("entries")->elements.size(), 1u);
  EXPECT_EQ(s.getIf<bool>("more"), false);
}

TEST_F(BankTest, RefusedInCallsOrder) {
  auto stale = transfer(100);
  ASSERT_EQ(send(alice, transfer(100)).status, 200);
  stale.key = "t2";
  const auto answer = send(alice, stale);
  EXPECT_EQ(answer.status, 409);
  const auto body = json(answer);
  EXPECT_EQ(body.getString("error"), "stale_debit");
  EXPECT_EQ(body.getString("debited"), "102");
  EXPECT_EQ(body.getString("amount"), "898");

  auto other = signedBy(alice, transfer(10));
  other.audience = "12D3KooWOther";
  ASSERT_TRUE(other.sign(alice.secretKey));
  EXPECT_EQ(error(bank->handle("transfer", other.toJson(), NOW)), "wrong_audience");
  EXPECT_EQ(error(send(alice, transfer(10), NOW + TIME_WINDOW_MS + 1)), "stale_timestamp");
  auto forged = signedBy(alice, transfer(10));
  forged.signature = signedBy(bob, transfer(10)).signature;
  EXPECT_EQ(error(bank->handle("transfer", forged.toJson(), NOW)), "bad_signature");
  EXPECT_EQ(error(send(person('\x23'), pp::bank::contract::BalanceFields{})), "unknown_account");
  auto notMine = signedBy(person('\x23'), OpenFields{typed(alice), filled('\x3f'), ""});
  EXPECT_EQ(error(bank->handle("open", notMine.toJson(), NOW)), "bad_signature");
  EXPECT_EQ(error(bank->handle("transfer", "{}", NOW)), "client_upgrade_required");
}

TEST_F(BankTest, ARestartReplaysTheJournal) {
  ASSERT_EQ(send(alice, transfer(100)).status, 200);
  const auto head = bank->book().headHash();
  ASSERT_NO_FATAL_FAILURE(reopen());
  EXPECT_EQ(bank->book().headHash(), head);
  EXPECT_EQ(json(send(bob, pp::bank::contract::BalanceFields{})).getString("available"), "100");
  // The first answer survives the restart, signatures and all.
  const auto first = json(send(bob, pp::bank::contract::StatementFields{0, 10}));
  EXPECT_EQ(first.getArray("entries")->elements.size(), 1u);
}

TEST_F(BankTest, TheFollowersPositionAndOpenChallengesSurviveARestart) {
  EXPECT_FALSE(bank->book().followed());
  ASSERT_TRUE(bank->followed(10, std::string(32, '\x0a'), {91, 92}));
  EXPECT_FALSE(bank->followed(10, std::string(32, '\x0b'), {})) << "a step moves on";
  ASSERT_TRUE(bank->challengeEnded(91));
  EXPECT_FALSE(bank->challengeEnded(91)) << "no longer open";
  ASSERT_NO_FATAL_FAILURE(reopen());
  ASSERT_TRUE(bank->book().followed());
  EXPECT_EQ(bank->book().followed()->first, 10u);
  EXPECT_EQ(bank->book().followed()->second, std::string(32, '\x0a'));
  EXPECT_EQ(bank->book().challenges(), (std::set<uint64_t>{92}));
}

TEST_F(BankTest, AStandbyFollowsAndTakesOver) {
  ASSERT_EQ(send(alice, transfer(100)).status, 200);
  auto journal = Journal::open(":memory:");
  ASSERT_TRUE(journal);
  auto standby = Standby::open(makeBook(), std::move(journal.value()));
  ASSERT_TRUE(standby);
  auto feed = bank->journal().after((*standby)->last(), 100);
  ASSERT_TRUE(feed);
  EXPECT_FALSE((*standby)->take(2, feed->front().second)) << "out of order";
  for (const auto& [position, record] : feed.value()) {
    ASSERT_TRUE((*standby)->take(position, record));
  }
  EXPECT_EQ((*standby)->book().headHash(), bank->book().headHash());

  BankConfig config;
  config.audience = AUDIENCE;
  config.receiptPublicKey = receiptKey.publicKey;
  config.receiptSecretKey = receiptKey.secretKey;
  auto taken = Standby::takeOver(std::move(standby.value()), config, makeBook());
  ASSERT_TRUE(taken);
  bank = std::move(taken.value());
  EXPECT_EQ(json(send(bob, pp::bank::contract::BalanceFields{})).getString("available"), "100");
}
