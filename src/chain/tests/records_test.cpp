// The records the bank sends (projects/ledger DESIGN § 2, "A record's id, window and fee, exactly"), and the series'
// and vault's adapters: each built, signed and packed as a node takes it, and read back.

#include "TestChain.h"

#include "bank/chain/Records.h"
#include "bank/chain/programs/Series.h"
#include "bank/chain/programs/Vault.h"

#include "crypto/MlDsa.h"
#include "ledger/chain/RecordHandler.h"
#include "ledger/chain/TxFees.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/ledger/AccountIds.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Series.h"
#include "ledger/program/Vault.h"

#include <gtest/gtest.h>

#include <limits>

using namespace pp;
using namespace pp::bank::chain;
using namespace pp::bank::chain::programs;
namespace engine = pp::bank::engine;
using pp::ledger::Ledger;
using pp::ledger::program::BuiltIn;

namespace {

constexpr int64_t NOW_S = 1'800'000'000;
constexpr uint64_t VAULT_ID = 9;
constexpr uint64_t SERIES_ID = 7;
constexpr uint64_t RETURN_COST = 5;

ledger::BlockChainConfig configWith(int64_t span, uint64_t returnCost) {
  ledger::BlockChainConfig config;
  config.networkId = "testnet";
  config.slotDuration = 1;
  config.maxValidationTimespanSeconds = static_cast<uint64_t>(span);
  config.maxCustomMetaSize = 4096;
  config.minFeeCoefficients = {1, 1, 1};
  config.programs.enabled = {BuiltIn::SERIES, BuiltIn::VAULT};
  config.programs.costs = {{BuiltIn::VAULT, ledger::program::vault::M_RETURN, returnCost}};
  return config;
}

ChainConfig chainOf(const ledger::BlockChainConfig& config, std::optional<ledger::BlockChainConfig> pending = {}) {
  ChainConfig out;
  out.inForce = config;
  if (pending) {
    out.pending = ledger::PendingChainConfig{9, *pending};
  }
  return out;
}

LedgerSigner signer() {
  auto pair = crypto::MlDsa::GenerateKeyPairFromSeed(crypto::ByteVector(32, 0x5a));
  EXPECT_TRUE(pair);
  return LedgerSigner{1'000'123, std::string(pair->public_key.begin(), pair->public_key.end()),
                      std::string(pair->secret_key.begin(), pair->secret_key.end())};
}

/** The packed record, its call and its signer's signature checked. */
Ledger::TxProgramCall callIn(const std::string& packed, const LedgerSigner& by) {
  auto record = ledger::utl::binaryUnpack<Ledger::Record>(packed);
  EXPECT_TRUE(record);
  EXPECT_EQ(record.value().type, Ledger::T_PROGRAM_CALL);
  EXPECT_EQ(record.value().signatures.size(), 1u);
  const std::string message = record.value().signingMessage("testnet");
  auto verified = crypto::MlDsa::Verify(
      crypto::ByteVector(by.publicKey.begin(), by.publicKey.end()), crypto::ByteVector(message.begin(), message.end()),
      crypto::ByteVector(record.value().signatures.at(0).begin(), record.value().signatures.at(0).end()));
  EXPECT_TRUE(verified && verified.value()) << "signed by the ledger key for the network";
  auto typed = record.value().decode();
  EXPECT_TRUE(typed);
  return std::get<Ledger::TxProgramCall>(typed.value());
}

} // namespace

TEST(RecordsTest, AnIdIsTheEnginesPinned) {
  // A record rebuilt by a restart or a standby, or by a later build, carries the first one's id.
  EXPECT_EQ(engine::recordId(engine::RecordKind::Return, engine::objectOf(3)), 17289248717461374122u);
  EXPECT_EQ(engine::recordId(engine::RecordKind::Commit, engine::objectOf(4)), 9146513173496708450u);
}

TEST(RecordsTest, TheRulesComeFromTheProvenConfigTheStricterWithAChangePending) {
  auto rules = recordRulesOf(chainOf(configWith(3600, RETURN_COST)));
  ASSERT_TRUE(rules) << rules.error().message;
  EXPECT_EQ(rules.value().networkId, "testnet");
  EXPECT_EQ(rules.value().windowSeconds, 3600);
  EXPECT_EQ(recordRulesOf(chainOf(configWith(86400, RETURN_COST))).value().windowSeconds, RECORD_WINDOW_SECONDS)
      << "a network's day is cut to the bank's hour";
  EXPECT_EQ(rules.value().configs.size(), 1u);

  auto pending = recordRulesOf(chainOf(configWith(3600, RETURN_COST), configWith(600, RETURN_COST * 2)));
  ASSERT_TRUE(pending);
  EXPECT_EQ(pending.value().windowSeconds, 600) << "the shorter window";
  EXPECT_EQ(pending.value().configs.size(), 2u);

  EXPECT_FALSE(recordRulesOf(chainOf(configWith(60, RETURN_COST)))) << "no room past the minute's opening";
  auto otherNetwork = configWith(3600, RETURN_COST);
  otherNetwork.networkId = "another";
  EXPECT_FALSE(recordRulesOf(chainOf(configWith(3600, RETURN_COST), otherNetwork))) << "a pending network change";
}

TEST(RecordsTest, AReturnIsBuiltSignedAndReadBack) {
  const auto rules = recordRulesOf(chainOf(configWith(3600, RETURN_COST))).value();
  const LedgerSigner by = signer();
  const CallRecord call = returnCall(VAULT_ID, DepositReturn{3, 400});
  auto built = buildRecord(rules, std::string(32, '\x01'), by, call, NOW_S);
  ASSERT_TRUE(built) << built.error().message;

  const Ledger::TxProgramCall tx = callIn(built.value().bytes, by);
  EXPECT_EQ(tx.fromWalletId, by.account);
  EXPECT_EQ(tx.toWalletId, VAULT_ID);
  EXPECT_EQ(tx.method, ledger::program::vault::M_RETURN);
  EXPECT_EQ(tx.amount, 0u);
  EXPECT_EQ(returnOf(tx.meta).value(), (DepositReturn{3, 400}));
  EXPECT_EQ(tx.idempotentId, engine::recordId(engine::RecordKind::Return, engine::objectOf(3)));
  EXPECT_EQ(built.value().id, tx.idempotentId);
  EXPECT_EQ(tx.validationTsMin, NOW_S - 60);
  EXPECT_EQ(tx.validationTsMax, NOW_S - 60 + 3600);
  EXPECT_EQ(built.value().untilSec, tx.validationTsMax) << "what the engine journals as the window's end";

  const auto size = ledger::chain_tx::calculateSizeFee(rules.configs.at(0), tx.meta.size() + call.effectsBytes);
  ASSERT_TRUE(size);
  EXPECT_EQ(tx.fee, size.value() + RETURN_COST) << "the size fee on the arguments and the effects, and the cost";
}

TEST(RecordsTest, WithAChangePendingTheFeeIsTheLarger) {
  const auto rules = recordRulesOf(chainOf(configWith(3600, RETURN_COST), configWith(3600, 50))).value();
  const LedgerSigner by = signer();
  auto built = buildRecord(rules, std::string(32, '\x01'), by, returnCall(VAULT_ID, DepositReturn{3, 400}), NOW_S);
  ASSERT_TRUE(built) << built.error().message;
  const Ledger::TxProgramCall tx = callIn(built.value().bytes, by);
  const auto call = returnCall(VAULT_ID, DepositReturn{3, 400});
  EXPECT_EQ(tx.fee,
            ledger::chain_tx::calculateSizeFee(rules.configs.at(1), tx.meta.size() + call.effectsBytes).value() + 50);
}

TEST(RecordsTest, EachIdACallNamesCountsEightBytesOfItsSizeFee) {
  auto config = configWith(3600, RETURN_COST);
  config.freeCustomMetaSize = 0; // every byte priced
  const auto rules = recordRulesOf(chainOf(config)).value();
  const LedgerSigner by = signer();
  CallRecord named = returnCall(VAULT_ID, DepositReturn{3, 400});
  auto plain = buildRecord(rules, std::string(32, '\x01'), by, named, NOW_S);
  for (uint64_t id = 101; id <= 300; ++id) {
    named.newAccountIds.push_back(id); // 1600 bytes named: past a KiB of the size fee
  }
  auto naming = buildRecord(rules, std::string(32, '\x01'), by, named, NOW_S);
  ASSERT_TRUE(plain && naming);
  const Ledger::TxProgramCall without = callIn(plain.value().bytes, by);
  const Ledger::TxProgramCall with = callIn(naming.value().bytes, by);
  EXPECT_EQ(
      with.fee,
      ledger::chain_tx::calculateSizeFee(rules.configs.at(0), with.meta.size() + named.effectsBytes + 200 * 8).value() +
          RETURN_COST)
      << "made or not (PG051)";
  EXPECT_GT(with.fee, without.fee);
}

TEST(RecordsTest, ACallPastWhatARecordMayCarryIsRefusedOnTheConfigAlone) {
  const auto rules = recordRulesOf(chainOf(configWith(3600, RETURN_COST))).value(); // 4096 bytes at most
  CallRecord named = returnCall(VAULT_ID, DepositReturn{3, 400});
  for (uint64_t id = 101; id <= 700; ++id) {
    named.newAccountIds.push_back(id); // 4800 bytes named
  }
  auto built = buildRecord(rules, std::string(32, '\x01'), signer(), named, NOW_S);
  ASSERT_FALSE(built);
  EXPECT_EQ(built.error().code, E_CHAIN_REFUSES) << built.error().message;
  EXPECT_EQ(refusedStop("the return", built.error()),
            "the return: the chain would refuse it: " + built.error().message);
  EXPECT_EQ(refusedStop("the return", RoeErrorBase("a read failed")), "") << "any other error is tried again";
}

TEST(RecordsTest, ACommitmentIsBuiltForItsPeriodAndReadBack) {
  const auto rules = recordRulesOf(chainOf(configWith(3600, RETURN_COST))).value();
  const LedgerSigner by = signer();
  const Commitment c{4, std::string(32, '\x7e'), 12'345, 3, 17, false, 6};
  auto built = buildRecord(rules, std::string(32, '\x01'), by, commitCall(SERIES_ID, c, 250), NOW_S);
  ASSERT_TRUE(built) << built.error().message;

  const Ledger::TxProgramCall tx = callIn(built.value().bytes, by);
  EXPECT_EQ(tx.toWalletId, SERIES_ID);
  EXPECT_EQ(tx.method, ledger::program::series::M_COMMIT);
  EXPECT_EQ(tx.amount, 250u) << "a late one pays its fee in";
  EXPECT_EQ(commitmentOf(tx.meta).value(), c);
  EXPECT_EQ(tx.idempotentId, engine::recordId(engine::RecordKind::Commit, engine::objectOf(4)));
  auto decoded = ledger::program::series::Commit::decode(tx.meta);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded.value().period, 4u) << "the period it commits, which the series checks is the one due (PG049)";
}

TEST(RecordsTest, AReturnsEffectsFitItsBound) {
  // What a node fills in for a return (pp-ledger WIRE_SCHEMA, the vault): the deposit, the payout and the state written,
  // the vault's balance and `held` after.
  namespace vault = ledger::program::vault;
  Ledger::ProgramEffects effects;
  Ledger::ProgramEffects::Account v;
  v.id = 1'000'000'000;
  v.deltas[0] = -1'000'000'000'000;
  v.held = 5'000'000'000'000;
  v.writes = {{"deposits", 1'000 * vault::Deposit::BYTES, std::string(vault::Deposit::BYTES, '\x11')},
              {"payouts", 1'000 * vault::Payout::BYTES, std::string(vault::Payout::BYTES, '\x22')},
              {"state", 0, std::string(vault::State::BYTES, '\x33')}};
  effects.accounts.push_back(v);
  EXPECT_LE(ledger::utl::binaryPack(effects).size(), returnCall(VAULT_ID, DepositReturn{3, 400}).effectsBytes);
  EXPECT_GT(returnCall(VAULT_ID, DepositReturn{3, 400}).effectsBytes, 64u + 65u + 25u);
}

TEST(RecordsTest, ALateCommitsEffectsFitItsBound) {
  // A late commitment paying its fee (pp-ledger Series.cpp): the amount from the signer to the series, the fee from it
  // to the fee account, the rest back; the ring and the state's head written.
  namespace series = ledger::program::series;
  Ledger::ProgramEffects effects;
  Ledger::ProgramEffects::Account s;
  s.id = 1'000'000'000;
  s.deltas[0] = 0;
  s.held = 5'000'000'000'000;
  s.writes = {{"ring", 1'000 * series::Kept::BYTES, std::string(series::Kept::BYTES, '\x11')},
              {"state", 0, std::string(17, '\x22')}};
  Ledger::ProgramEffects::Account fee;
  fee.id = ledger::AccountIds::ID_FEE;
  fee.deltas[0] = 1'000'000'000;
  Ledger::ProgramEffects::Account signer;
  signer.id = 1'000'123;
  signer.deltas[0] = -1'000'000'000;
  effects.accounts = {s, fee, signer};
  const Commitment c{4, std::string(32, '\x7e'), 12'345, 3, 17, false, 6};
  EXPECT_LE(ledger::utl::binaryPack(effects).size(), commitCall(SERIES_ID, c).effectsBytes);
}

TEST(RecordsTest, AdaptersRefuseOtherBytes) {
  EXPECT_FALSE(returnOf("x"));
  EXPECT_FALSE(commitmentOf(""));
}

namespace {

using test_chain::ScriptedView;
using test_chain::TestChain;

Concluded included(uint64_t id, uint64_t height) {
  return Concluded{{Settle{id, engine::SettledEffect::Outcome::Included, height}}, {}};
}

} // namespace

TEST(UntilFinalTest, AReadIsTakenOnceItsBlockIsFinalAndStillTheChains) {
  TestChain chain(20);
  ScriptedView view(chain);
  view.state.tip = 20;
  UntilFinal held;
  held.offer(ReadAt{12, chain.at(12).hash}, included(1, 12));
  held.offer(ReadAt{15, chain.at(15).hash}, Concluded{{}, {Withdrawn{4, 2}}});

  auto early = held.take(view, 11);
  ASSERT_TRUE(early);
  EXPECT_TRUE(early.value().empty()) << "not final yet";
  EXPECT_EQ(held.held(), 2u);

  auto first = held.take(view, 14);
  ASSERT_TRUE(first);
  EXPECT_EQ(first.value(), included(1, 12));
  auto second = held.take(view, 20);
  ASSERT_TRUE(second);
  const std::vector<Withdrawn> withdrawn{Withdrawn{4, 2}};
  EXPECT_EQ(second.value().withdrawn, withdrawn);
  EXPECT_EQ(held.held(), 0u);
}

TEST(UntilFinalTest, AReadOfABlockRewoundIsDropped) {
  TestChain chain(20);
  ScriptedView view(chain);
  view.state.tip = 20;
  UntilFinal held;
  held.offer(ReadAt{15, chain.at(15).hash}, included(1, 15));
  chain.rewind(13, 20);
  auto taken = held.take(view, 18);
  ASSERT_TRUE(taken);
  EXPECT_TRUE(taken.value().empty()) << "block 15 is another now: a later read concludes again";
  EXPECT_EQ(held.held(), 0u);
}

TEST(UntilFinalTest, NothingOrTheSameAgainIsNotHeld) {
  TestChain chain(20);
  UntilFinal held;
  held.offer(ReadAt{12, chain.at(12).hash}, Concluded{});
  EXPECT_EQ(held.held(), 0u);
  held.offer(ReadAt{12, chain.at(12).hash}, included(1, 12));
  held.offer(ReadAt{13, chain.at(13).hash}, included(1, 12));
  EXPECT_EQ(held.held(), 1u) << "the same conclusion waits once, at its first read";
  held.offer(ReadAt{14, chain.at(14).hash}, included(2, 14));
  EXPECT_EQ(held.held(), 2u);
}

TEST(StillOpenTest, NeitherOneShownSettledNorOnePastItsWindowIsSent) {
  const auto record = [](uint64_t id, int64_t untilSec) {
    engine::RecordEffect r;
    r.id = id;
    r.untilSec = untilSec;
    return r;
  };
  const std::vector<engine::RecordEffect> pending{record(1, 100), record(2, 100), record(3, 99)};
  const std::vector<Settle> shown{{2, engine::SettledEffect::Outcome::Included, 7}};
  const auto open = stillOpen(pending, shown, 100);
  ASSERT_EQ(open.size(), 1u) << "2 is in a block, waiting to be final; 3's window ended";
  EXPECT_EQ(open.front().id, 1u);
  EXPECT_EQ(stillOpen(pending, {}, 99).size(), 3u) << "the window's last second still sends";
}

TEST(SlotScaleTest, TheBooksScaleIsTheChainsOrAStopNamingBoth) {
  ChainConfig config;
  config.inForce.genesisTime = 1'700'000'000;
  config.inForce.slotDuration = 5;
  const engine::SlotClock same{1'700'000'000'000, 5000};
  EXPECT_EQ(slotScaleStop(same, config), "");

  const std::string other = slotScaleStop(engine::SlotClock{1'700'000'000'001, 5000}, config);
  EXPECT_NE(other.find("book.genesis_ms 1700000000001"), std::string::npos) << other;
  EXPECT_NE(other.find("genesis time 1700000000 s"), std::string::npos) << other;
  EXPECT_NE(slotScaleStop(engine::SlotClock{1'700'000'000'000, 5001}, config), "");
  EXPECT_NE(slotScaleStop(engine::SlotClock{1'700'000'000'000, 0}, config), "");

  // A config pending must keep the scale too (slot timing is fixed at genesis).
  config.pending = ledger::PendingChainConfig{9, config.inForce};
  EXPECT_EQ(slotScaleStop(same, config), "");
  config.pending->config.slotDuration = 6;
  EXPECT_NE(slotScaleStop(same, config).find("slot length 6 s"), std::string::npos);

  // At the edges of each number: a time the book's ms cannot hold is never its scale.
  ChainConfig edge;
  for (const int64_t t : {std::numeric_limits<int64_t>::min(), int64_t{-1}, std::numeric_limits<int64_t>::max()}) {
    edge.inForce.genesisTime = t;
    edge.inForce.slotDuration = 1;
    EXPECT_NE(slotScaleStop(engine::SlotClock{0, 1000}, edge), "") << t;
  }
  edge.inForce.genesisTime = 0;
  edge.inForce.slotDuration = std::numeric_limits<uint64_t>::max();
  EXPECT_NE(slotScaleStop(engine::SlotClock{0, 1000}, edge), "");

  // From review: numbers whose product in ms wraps onto the book's own: refused by the guards, not by the wrap.
  edge.inForce.slotDuration = (uint64_t{1} << 61) + 1; // × 1000 ≡ 1000 mod 2^64
  EXPECT_NE(slotScaleStop(engine::SlotClock{0, 1000}, edge), "");
  edge.inForce.slotDuration = 1;
  edge.inForce.genesisTime = int64_t{1} << 61; // × 1000 ≡ 0 mod 2^64
  EXPECT_NE(slotScaleStop(engine::SlotClock{0, 1000}, edge), "");
}
