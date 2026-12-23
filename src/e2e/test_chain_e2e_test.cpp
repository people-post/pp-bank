// End to end on pp-ledger's test chain (projects/ledger DESIGN § 4): the bank's own setup steps, teller and ledger link
// over `ClientChainView`, pp-ledger's client reaching the chain through its in-process transport, on one clock, the
// chain's, which the test moves. Customers call the teller as the bindings do; a customer's deposit is its own program
// call to the vault.

#include "TestBank.h"

#include "bank/chain/ClientChainView.h"
#include "bank/chain/Proven.h"
#include "bank/contract/Account.h"
#include "bank/contract/Calls.h"
#include "bank/contract/Encoding.h"
#include "bank/engine/OwnedLeaf.h"
#include "bank/host/DataFolder.h"
#include "bank/host/LedgerLink.h"
#include "bank/host/SetupRun.h"
#include "bank/host/Teller.h"

#include "common/ValueJson.h"
#include "crypto/SodiumUtil.h"
#include "ledger/client/Client.h"
#include "ledger/ledger/AccountIds.h"
#include "ledger/operation/Operation.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Owner.h"
#include "ledger/program/Series.h"
#include "ledger/program/Statement.h"
#include "ledger/program/Vault.h"
#include "ledger/test_chain/TestChain.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace pp;
using namespace pp::bank;
using namespace pp::bank::engine::test_bank;
using contract::CallName;
using ledger::program::BuiltIn;
namespace owned = pp::ledger::program::owned;

namespace {

/** Each step of the link, then the chain moved on: rounds before a wait counts as failed. */
constexpr int MAX_ROUNDS = 3000;
/** How far the clock moves when nothing is pooled and every block is final: well inside a commitment's deadline. */
constexpr uint64_t IDLE_SECONDS = 600;
// A clock transfer's fee (move()).
constexpr uint64_t CLOCK_FEE = 10'000;
// The clock's step while it moves slowly (move()).
constexpr uint64_t SLOW_SECONDS = 60;
constexpr uint64_t DEPOSIT = 10'000;
constexpr uint64_t PAID = 3'000;
constexpr uint64_t WITHDRAWN = 2'000;
/** What a customer's own deposit call pays: above any minimum the test chain asks. */
constexpr uint64_t CALL_FEE = 100'000;

/** A customer: a key, an identity seed, and the leaf it holds in the bank's tree. */
struct Customer {
  Person person;
  std::string seed;
  std::optional<engine::OwnedLeaf> leaf;
};

uint64_t number(const common::Object& o, const std::string& key) {
  const auto text = o.getString(key);
  EXPECT_TRUE(text) << "no " << key << " in " << common::DumpJson(o);
  return text ? std::stoull(*text) : 0;
}

std::string bytes(const common::Object& o, const std::string& key) {
  const auto text = o.getString(key);
  const auto raw = text ? contract::fromBase64Url(*text) : std::nullopt;
  EXPECT_TRUE(raw) << "no " << key << " in " << common::DumpJson(o);
  return raw.value_or("");
}

/**
 * The parameter: a restart before every third of the link's steps, the view, the data folder, the bank and the link
 * all made again from the journal, as a new process would (projects/ledger DESIGN § 4, "a restart at each step's
 * edge").
 */
class TestChainEndToEnd : public ::testing::TestWithParam<bool> {
protected:
  std::unique_ptr<ledger::TestChain> chain;
  ledger::Client client;
  std::unique_ptr<chain::ClientChainView> view;
  std::filesystem::path dir;
  host::HostConfig config;
  std::unique_ptr<host::DataFolder> folder;
  std::unique_ptr<engine::Bank> opened;
  host::LedgerKey key;
  std::unique_ptr<host::Teller> teller;
  std::unique_ptr<host::LedgerLink> link;
  /** The link's state after its last step; the sends refused by the links before a restart, and the last reason. */
  host::LedgerState last;
  uint64_t refusedBefore{0};
  std::string refusalBefore;
  std::vector<std::string> said;

  const ledger::TestChain::Account& ledgerAccount() const { return chain->accounts().at(0); }
  const ledger::TestChain::Account& payer() const { return chain->accounts().at(1); }
  const ledger::TestChain::Account& destination() const { return chain->accounts().at(2); }
  /** The accounts whose transfers stand for a live network's traffic (move()). */
  const ledger::TestChain::Account& clock() const { return chain->accounts().at(3); }
  const ledger::TestChain::Account& clockTo() const { return chain->accounts().at(4); }
  uint64_t clockTransfers{0};
  /** The clock a minute on at a time, nothing made final ahead of it (move()). */
  bool slowly{false};
  /** The link's steps so far: with the parameter, a restart before every third one (until()). */
  uint64_t steps{0};

  void SetUp() override {
    ledger::TestChain::Options options;
    options.accounts = 5;
    // The ledger account's stake, rent and fees; the payer's deposits; the clock's transfers (move()).
    options.balance = 180'000'000; // five, within the reserve (2^30 less the miner's tenth)
    auto made = ledger::TestChain::create(options);
    ASSERT_TRUE(made) << made.error().message;
    chain = std::move(made.value());
    client.setTransport(chain->transport());
    view = std::make_unique<chain::ClientChainView>(client, chain->genesisHash());
    auto meta = client.fetchGenesisMeta();
    ASSERT_TRUE(meta) << meta.error().message;
    const auto& net = meta.value().config;

    std::string name = ::testing::UnitTest::GetInstance()->current_test_info()->name();
    std::replace(name.begin(), name.end(), '/', '_');
    dir = std::filesystem::temp_directory_path() / ("pp_bank_test_chain_e2e_" + name);
    std::filesystem::remove_all(dir);
    config.dataDir = dir.string();
    const uint64_t first = destination().id + 100; // the setup's accounts, past the chain's own
    config.book.series = first;
    config.book.vault = first + 1;
    config.book.bond = first + 2;
    config.book.cap = 1'000'000;
    config.book.leastDeposit = 100;
    config.book.fees = {{CallName::Transfer, 2}, {CallName::Withdraw, 3}};
    config.book.clock = engine::SlotClock{net.genesisTime * 1000, net.slotDuration * 1000};
    // Its periods inside finality's room (DESIGN § 2): (period + deadline) · slot > 2 · finality + a record's window.
    config.book.startSlot = static_cast<uint64_t>(chain->now() - net.genesisTime) / net.slotDuration + 10;
    config.book.periodSlots = 1'440;
    config.book.deadlineSlots = 360;
    config.book.graceSlots = 43'200;
    config.book.kept = 16;
    host::LedgerSettings ledger;
    ledger.relay = "the test chain";
    ledger.genesisHash =
        crypto::BytesToHex(crypto::ByteVector(chain->genesisHash().begin(), chain->genesisHash().end()));
    ledger.account = ledgerAccount().id;
    ledger.rentWeeks = 1;
    config.ledger = ledger;
    config.setup.stake = 100'000;
    config.setup.depositsKept = 8;
    config.setup.payoutsKept = 8;

    auto f = host::DataFolder::open(config.dataDir);
    ASSERT_TRUE(f) << f.error().message;
    folder = std::move(f.value());
    auto bank = host::openBank(config, *folder);
    ASSERT_TRUE(bank) << bank.error().message;
    opened = std::move(bank.value());
    // The ledger key: the key of the chain's account, 1-of-1, as the setup asks of the bank's ledger account.
    key = host::LedgerKey{ledgerAccount().publicKey, ledgerAccount().privateKey, chain->genesisHash()};
  }

  void TearDown() override {
    // Every record the bank sent was one the chain took: a refusal is an alarm (a fee unpaid, a record out of turn).
    EXPECT_EQ(refusedBefore + last.refused, 0u) << (last.lastRefusal.empty() ? refusalBefore : last.lastRefusal);
    link.reset();
    teller.reset();
    opened.reset();
    folder.reset();
    chain.reset();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  }

  /**
   * The chain on: what is pooled into the next block; else every block final (else the clock a little on) and a
   * block after it, as a live network's traffic makes. A block is final to the bank only under a tip whose slot
   * starts at or after its `finalAt` (ClientChainView), so a chain that made none after would hold nothing final.
   */
  void move() {
    auto stepped = chain->step();
    if (stepped) {
      return;
    }
    ASSERT_EQ(stepped.error().code, ledger::TestChain::E_NOTHING_TO_SEAL) << stepped.error().message;
    if (slowly) {
      ASSERT_TRUE(chain->advance(SLOW_SECONDS));
    } else {
      const int64_t before = chain->now();
      ASSERT_TRUE(chain->finalize());
      if (chain->now() == before) {
        ASSERT_TRUE(chain->advance(IDLE_SECONDS));
      }
    }
    namespace op = ledger::operation;
    op::Common common;
    common.networkId = chain->networkId();
    common.genesisHash = chain->genesisHash();
    common.signers.account = clock().id;
    common.signers.publicKeys = {clock().publicKey};
    common.window = op::windowFrom(chain->now(), 600);
    common.idempotentId = ++clockTransfers;
    common.createdAt = chain->now();
    auto built = op::transfer(common, clockTo().id, 1, CLOCK_FEE);
    ASSERT_TRUE(built) << built.error().message;
    ASSERT_TRUE(op::sign(built.value(), clock().privateKey));
    auto record = op::signedRecord(built.value());
    ASSERT_TRUE(record) << record.error().message;
    auto sent = client.submitTransaction(record.value(), std::chrono::seconds(5));
    ASSERT_TRUE(sent) << sent.error().message;
    ASSERT_TRUE(chain->step());
  }

  /** `pp-bank setup`'s steps on the chain's clock, the chain moved at each pause. */
  host::SetupEnd setUpOnChain() {
    chain::Setup setup(*view, host::setupTermsOf(config, opened->receiptPublicKey()),
                       chain::LedgerSigner{ledgerAccount().id, key.publicKey, key.secretKey}, key.genesisHash);
    int pauses = 0;
    return host::stepSetup(
        setup, *view, *opened, [this] { return chain->now(); }, [&pauses] { return pauses >= MAX_ROUNDS; },
        [&] {
          ++pauses;
          move();
        },
        [this](const std::string& line) { said.push_back(line); });
  }

  /** The bank as it runs once set up: the teller on the chain's clock, the link stepped by the test. */
  void run() {
    teller = std::make_unique<host::Teller>(std::move(opened), [this] { return chain->now() * 1000; });
    link = std::make_unique<host::LedgerLink>(*teller, *view, config.ledger->relay, key, config.ledger->rentWeeks);
  }

  /** The bank stopped and started again: nothing kept but the journal in the data folder and the chain. */
  void restart() {
    refusedBefore += last.refused;
    if (!last.lastRefusal.empty()) {
      refusalBefore = last.lastRefusal;
    }
    last = {};
    link.reset();
    teller.reset();
    folder.reset();
    view = std::make_unique<chain::ClientChainView>(client, chain->genesisHash());
    auto f = host::DataFolder::open(config.dataDir);
    ASSERT_TRUE(f) << f.error().message;
    folder = std::move(f.value());
    auto bank = host::openBank(config, *folder);
    ASSERT_TRUE(bank) << bank.error().message;
    opened = std::move(bank.value());
    run();
  }

  /** The link stepped and the chain moved until `done`; false, with what the link last said, when it never is. */
  ::testing::AssertionResult until(const std::string& what, const std::function<bool()>& done) {
    host::LedgerState& state = last;
    for (int round = 0; round < MAX_ROUNDS; ++round) {
      // Before every third step, not every one: a read's conclusions wait in memory for its block to be final (DESIGN
      // § 2), so a bank restarted before a later step sees the block final settles nothing. Every third step moves
      // the restart across each kind of step's edge.
      if (GetParam() && steps++ % 3 == 0) {
        restart();
        if (::testing::Test::HasFatalFailure()) {
          return ::testing::AssertionFailure() << what << ": the restart failed";
        }
      }
      state = link->step();
      if (!state.stop.empty()) {
        return ::testing::AssertionFailure() << what << ": the link stopped: " << state.stop;
      }
      if (done()) {
        return ::testing::AssertionSuccess();
      }
      move();
    }
    return ::testing::AssertionFailure() << what << ": not after " << MAX_ROUNDS << " rounds; the link waits for '"
                                         << state.waits << "', last error '" << state.lastError << "', last refusal '"
                                         << state.lastRefusal << "'";
  }

  engine::Answer call(const Customer& who, contract::CallFields fields) {
    contract::SignedCall c{teller->audience(), who.person.id, std::move(fields), chain->now() * 1000};
    EXPECT_TRUE(c.sign(who.person.secretKey));
    return teller->call(contract::nameOf(c.call()), c.toJson());
  }
  common::Object ok(const Customer& who, contract::CallFields fields) {
    const auto answer = call(who, std::move(fields));
    EXPECT_EQ(answer.status, 200) << answer.json;
    auto parsed = common::ParseObject(answer.json);
    EXPECT_TRUE(parsed) << answer.json;
    return parsed ? parsed.value() : common::Object{};
  }

  Customer open(char fill) {
    Customer c{person(fill), std::string(32, static_cast<char>(fill + 1)), std::nullopt};
    const std::string state = contract::accountState(c.seed, config.book.series, 0);
    const auto answer = ok(c, contract::OpenFields{std::string(1, '\x01') + c.person.publicKey, state, ""});
    owned::Ids ids;
    ids.kind = ledger::program::Leaf::KIND_CLAIM;
    ids.accountId = c.person.id.bytes();
    c.leaf.emplace(ids, state, number(answer, "period"));
    return c;
  }

  uint64_t available(const Customer& who) { return number(ok(who, contract::BalanceFields{}), "available"); }

  /** The payer's own call to the vault: `amount` in, for `reference`. */
  void deposit(const std::string& reference, uint64_t amount, uint64_t idempotentId) {
    namespace op = ledger::operation;
    op::Common common;
    common.networkId = chain->networkId();
    common.genesisHash = chain->genesisHash();
    common.signers.account = payer().id;
    common.signers.publicKeys = {payer().publicKey};
    common.window = op::windowFrom(chain->now(), 600);
    common.idempotentId = idempotentId;
    common.createdAt = chain->now();
    ledger::program::vault::DepositArgs args;
    args.reference = reference;
    auto built = op::programCall(common, config.book.vault, BuiltIn::VAULT, ledger::program::vault::M_DEPOSIT,
                                 args.encode(), amount, {}, CALL_FEE);
    ASSERT_TRUE(built) << built.error().message;
    ASSERT_TRUE(op::sign(built.value(), payer().privateKey));
    auto record = op::signedRecord(built.value());
    ASSERT_TRUE(record) << record.error().message;
    auto sent = client.submitTransaction(record.value(), std::chrono::seconds(5));
    ASSERT_TRUE(sent) << sent.error().message;
  }

  int64_t balanceOnChain(uint64_t id) {
    auto account = client.fetchUserAccount(id);
    EXPECT_TRUE(account) << (account ? "" : account.error().message);
    return account ? account.value().wallet.mBalances[ledger::AccountIds::ID_GENESIS] : -1;
  }

  /** The series as the chain keeps it now. */
  ledger::program::series::State series() {
    auto at = chain::programAt(*view, config.book.series, BuiltIn::SERIES, "the series");
    EXPECT_TRUE(at) << (at ? "" : at.error().message);
    if (!at) {
      return {};
    }
    auto terms = ledger::program::series::Terms::decode(at.value().second.terms);
    EXPECT_TRUE(terms);
    auto state = ledger::program::series::State::read(terms.value(), at.value().second);
    EXPECT_TRUE(state) << (state ? "" : state.error().message);
    return state ? state.value() : ledger::program::series::State{};
  }

  /** `who`'s `proof` of `period`: each leaf opens to the root the series keeps for it. */
  void checkProof(const Customer& who, uint64_t period) {
    const auto proof = ok(who, contract::ProofFields{period});
    std::string root;
    for (const auto& kept : series().kept) {
      if (kept.period == period) {
        root = kept.root;
      }
    }
    ASSERT_FALSE(root.empty()) << "the series keeps no commitment of period " << period;
    const auto* leaves = proof.getArray("leaves");
    ASSERT_TRUE(leaves != nullptr && !leaves->elements.empty()) << common::DumpJson(proof);
    for (const auto& value : leaves->elements) {
      const auto* one = std::get_if<std::shared_ptr<common::Object>>(&value);
      ASSERT_TRUE(one != nullptr && *one);
      const common::Object& l = **one;
      std::vector<std::pair<std::string, uint64_t>> credits;
      if (const auto* list = l.getArray("credits")) {
        for (const auto& cv : list->elements) {
          const auto* credit = std::get_if<std::shared_ptr<common::Object>>(&cv);
          ASSERT_TRUE(credit != nullptr && *credit);
          credits.emplace_back(bytes(**credit, "id"), number(**credit, "amount"));
        }
      }
      auto list = owned::creditList(credits);
      auto path = ledger::program::Path::decode(bytes(l, "path"));
      ASSERT_TRUE(list && path);
      const ledger::program::Leaf leaf{
          bytes(l, "key"),
          owned::contentHash(number(l, "debited"), bytes(l, "last_auth"), number(l, "credited_before"),
                             list.value().root().hash, bytes(l, "content")),
          number(l, "amount")};
      auto top = path.value().rootFrom(leaf);
      ASSERT_TRUE(top) << top.error().message;
      EXPECT_EQ(top.value().hash, root) << "the leaf opens to the root the series keeps";
    }
  }
};

TEST_P(TestChainEndToEnd, SetupDepositTransferCommitmentProofAndAWithdrawalPaid) {
  // The setup: the series, the vault and the bond, each in a final block.
  ASSERT_EQ(setUpOnChain(), host::SetupEnd::Done) << ::testing::PrintToString(said);
  run();

  // Two customers; a deposit paid in by the payer for alice, credited once final.
  Customer alice = open('\x21');
  Customer bob = open('\x41');
  const auto ref = ok(alice, contract::DepositRefFields{std::string(32, '\x61')});
  deposit(bytes(ref, "reference"), DEPOSIT, 1);
  ASSERT_TRUE(until("alice's deposit credited", [&] { return available(alice) == DEPOSIT; }));
  const uint64_t period = number(ok(alice, contract::BalanceFields{}), "period");

  // Alice pays bob.
  engine::OwnedLeaf leaf = *alice.leaf;
  leaf.bringTo(period);
  const uint64_t fee = 2;
  const std::string nonce(32, '\x62');
  ledger::program::Authorization auth;
  auth.series = config.book.series;
  auth.domain = std::string(contract::STATEMENT_DOMAIN);
  auth.key = leaf.key();
  auth.prevDebited = 0;
  auth.decrease = PAID + fee;
  auth.purpose = owned::creditPurposeToClaim(bob.person.id.bytes(), PAID, nonce);
  ASSERT_TRUE(auth.sign(alice.person.secretKey));
  ok(alice, contract::TransferFields{"e2e-transfer", bob.person.id, PAID, nonce, auth.encode()});
  ASSERT_EQ(available(bob), PAID);
  const uint64_t paidIn = number(ok(bob, contract::BalanceFields{}), "period");

  // Bob withdraws to a ledger account, in the same period: paid out once his period is committed and the payout due.
  engine::OwnedLeaf bobs = *bob.leaf;
  bobs.bringTo(paidIn);
  const uint64_t withdrawFee = 3;
  const int64_t before = balanceOnChain(destination().id);
  ok(bob, contract::WithdrawFields{
              "e2e-withdraw", WITHDRAWN, destination().id,
              authorize(bob.person, bobs, WITHDRAWN + withdrawFee,
                        owned::payoutPurpose(config.book.vault, WITHDRAWN, destination().id), config.book.series)});

  // The period committed: each one's leaf opens to the root the series keeps.
  ASSERT_TRUE(until("period " + std::to_string(paidIn) + "'s commitment in a block", [&] {
    const auto s = series();
    return !s.kept.empty() && s.kept.back().period >= paidIn;
  }));
  // `proof` answers `busy` until the commitment's block is final.
  ASSERT_TRUE(until("period " + std::to_string(paidIn) + "'s proof",
                    [&] { return call(alice, contract::ProofFields{paidIn}).status == 200; }));
  checkProof(alice, paidIn);
  checkProof(bob, paidIn);

  ASSERT_TRUE(until("bob's withdrawal paid",
                    [&] { return balanceOnChain(destination().id) == before + static_cast<int64_t>(WITHDRAWN); }));
}

TEST_P(TestChainEndToEnd, ReturnsThenTheCloseRefundingWhatTheFinalCommitmentDidntCount) {
  ASSERT_EQ(setUpOnChain(), host::SetupEnd::Done) << ::testing::PrintToString(said);
  run();
  Customer alice = open('\x21');
  const auto ref = ok(alice, contract::DepositRefFields{std::string(32, '\x61')});
  deposit(bytes(ref, "reference"), DEPOSIT, 1);
  ASSERT_TRUE(until("alice's deposit credited", [&] { return available(alice) == DEPOSIT; }));

  // A deposit with no reference of the bank's: returned whole to its sender, who is out only its own call's fee.
  const int64_t payerBefore = balanceOnChain(payer().id);
  deposit(std::string(32, '\x7f'), 5'000, 2);
  ASSERT_TRUE(until("the unknown deposit returned",
                    [&] { return balanceOnChain(payer().id) == payerBefore - static_cast<int64_t>(CALL_FEE); }));

  // A deposit past the cap (BA019): credited up to it, the rest returned.
  const uint64_t pastTheCap = config.book.cap - DEPOSIT + 700;
  const int64_t payerBeforeCap = balanceOnChain(payer().id);
  deposit(bytes(ref, "reference"), pastTheCap, 3);
  ASSERT_TRUE(until("the deposit past the cap credited up to it, the rest returned", [&] {
    return available(alice) == config.book.cap &&
           balanceOnChain(payer().id) == payerBeforeCap - static_cast<int64_t>(pastTheCap - 700 + CALL_FEE);
  }));

  // `setup close`: the bank closes with the period open now. The link does the rest: the final commitment, the vault's
  // close once the release delay and the check window have passed with no challenge open, the bond's release.
  auto closing =
      teller->withBank([](engine::Bank& bank, int64_t nowMs) { return bank.closing(bank.book().firstOpen(), nowMs); });
  ASSERT_TRUE(closing) << closing.error().message;
  const int64_t ledgerBefore = balanceOnChain(ledgerAccount().id);
  // A deposit landing once the closing period has taken its count and before the final commitment is in a block (the
  // vault takes none after): no commitment counts it, so the close refunds it to its sender. The window, made sure of:
  // a deposit (returned whole, a closing bank takes no new money) an hour and a half before the period's end, so the
  // close counts it while its return is not final yet, and the anchor holds the final commitment until it is.
  const uint64_t finalPeriod = closing.value().last;
  const uint64_t endSlot = config.book.startSlot + (finalPeriod + 1) * config.book.periodSlots;
  const int64_t endS = (config.book.clock.genesisMs + static_cast<int64_t>(endSlot * config.book.clock.slotMs)) / 1000;
  slowly = true;
  ASSERT_TRUE(
      until("an hour and a half before the closing period's end", [&] { return chain->now() >= endS - 5'400; }));
  ASSERT_LT(chain->now(), endS - 3'600);
  // From here the payer is out only the two deposits' call fees once both are back.
  const int64_t payerBeforeLate = balanceOnChain(payer().id);
  deposit(bytes(ref, "reference"), 2'000, 5);
  ASSERT_TRUE(until("the closing period's count", [&] {
    return teller->withBank([](engine::Bank& bank, int64_t) {
      const engine::Book& book = bank.book();
      return book.closing() && book.closedDeposits(*book.closing()).has_value();
    });
  }));
  teller->withBank([&](engine::Bank& bank, int64_t) {
    const engine::Book& book = bank.book();
    EXPECT_EQ(book.closedDeposits(*book.closing()), std::optional<uint64_t>(book.depositsFrom()))
        << "the deposit before the end counted";
    EXPECT_EQ(book.returnsOwed().size(), 1u) << "its return not final yet: the final commitment waits for it";
  });
  slowly = false;
  deposit(bytes(ref, "reference"), 4'000, 4);
  bool closed = false;
  ASSERT_TRUE(until("the bank closed", [&] { return closed = link->state().closed; }));
  EXPECT_TRUE(closed);
  const auto s = series();
  EXPECT_TRUE(s.ended) << "the final commitment";
  EXPECT_GT(balanceOnChain(ledgerAccount().id), ledgerBefore) << "the bond's stake back to the ledger account";
  // Back by the close's refund, not by a return: past the final count, no return of it built, its refund settled.
  const uint64_t late = teller->withBank([](engine::Bank& bank, int64_t) { return bank.book().depositsFrom(); }) - 1;
  const auto refundSettled = [&] {
    return teller->withBank([&](engine::Bank& bank, int64_t) {
      return bank.book().includedAt(engine::recordId(engine::RecordKind::Refund, engine::objectOf(late))).has_value();
    });
  };
  ASSERT_TRUE(until("the late deposit refunded", [&] {
    return balanceOnChain(payer().id) == payerBeforeLate - static_cast<int64_t>(2 * CALL_FEE) && refundSettled();
  }));
  teller->withBank([&](engine::Bank& bank, int64_t) {
    const engine::Book& book = bank.book();
    EXPECT_EQ(book.depositsFrom(), late + 1) << "no deposit after it";
    ASSERT_NE(book.deposit(late), nullptr);
    EXPECT_EQ(book.deposit(late)->deposit.amount, 4'000u) << "the late deposit is the last the bank saw";
    ASSERT_TRUE(book.closing());
    const auto counted = book.closedDeposits(*book.closing());
    ASSERT_TRUE(counted) << "the closing period closed";
    EXPECT_GE(late, *counted) << "the final commitment doesn't count it";
    const std::string object = engine::objectOf(late);
    EXPECT_FALSE(book.includedAt(engine::recordId(engine::RecordKind::Return, object))) << "no return in a block";
    EXPECT_EQ(book.pendingRecords().count(engine::recordId(engine::RecordKind::Return, object)), 0u);
  });
}

INSTANTIATE_TEST_SUITE_P(Steps, TestChainEndToEnd, ::testing::Bool(), [](const ::testing::TestParamInfo<bool>& test) {
  return test.param ? "RestartedEveryThirdStep" : "Running";
});

} // namespace
