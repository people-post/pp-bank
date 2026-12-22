// The records the bank sends (projects/ledger DESIGN § 2, "A record's id, window and fee, exactly"), and the series'
// and vault's adapters: each built, signed and packed as a node takes it, and read back.

#include "TestChain.h"

#include "bank/chain/Records.h"
#include "bank/chain/programs/Series.h"
#include "bank/chain/programs/Vault.h"

#include "crypto/MlDsa.h"
#include "ledger/chain/RecordHandler.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Series.h"
#include "ledger/program/Vault.h"

#include <gtest/gtest.h>

using namespace pp;
using namespace pp::bank::chain;
using namespace pp::bank::chain::programs;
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

ProvenAccount genesisOf(const ledger::BlockChainConfig& config, std::optional<ledger::BlockChainConfig> pending = {}) {
  ledger::GenesisAccountMeta meta;
  meta.config = config;
  if (pending) {
    meta.hasPending = true;
    meta.pending.activationEpoch = 9;
    meta.pending.config = *pending;
  }
  ProvenAccount account;
  account.wallet = ledger::Wallet{};
  account.attachment = meta.ltsToString();
  return account;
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

TEST(RecordsTest, AnIdIsDerivedFromWhatTheRecordIsFor) {
  // Pinned: a record rebuilt by a restart or a standby must carry the same id as the first.
  EXPECT_EQ(recordId(RecordKind::Return, {9, 3}), 4701642610961747432u);
  EXPECT_EQ(recordId(RecordKind::Commit, {7, 4}), 6088357828904286594u);
  EXPECT_NE(recordId(RecordKind::Return, {9, 3}), recordId(RecordKind::Payout, {9, 3})) << "kinds never collide";
  EXPECT_NE(recordId(RecordKind::Return, {9, 3}), recordId(RecordKind::Return, {9, 4}));
}

TEST(RecordsTest, TheRulesComeFromTheProvenConfigTheStricterWithAChangePending) {
  auto rules = recordRulesOf(genesisOf(configWith(3600, RETURN_COST)));
  ASSERT_TRUE(rules) << rules.error().message;
  EXPECT_EQ(rules.value().networkId, "testnet");
  EXPECT_EQ(rules.value().windowSeconds, 3600);
  EXPECT_EQ(rules.value().configs.size(), 1u);

  auto pending = recordRulesOf(genesisOf(configWith(3600, RETURN_COST), configWith(600, RETURN_COST * 2)));
  ASSERT_TRUE(pending);
  EXPECT_EQ(pending.value().windowSeconds, 600) << "the shorter window";
  EXPECT_EQ(pending.value().configs.size(), 2u);

  EXPECT_FALSE(recordRulesOf(genesisOf(configWith(60, RETURN_COST)))) << "no room past the minute's opening";
  EXPECT_FALSE(recordRulesOf(ProvenAccount{})) << "no genesis account";
}

TEST(RecordsTest, AReturnIsBuiltSignedAndReadBack) {
  const auto rules = recordRulesOf(genesisOf(configWith(3600, RETURN_COST))).value();
  const LedgerSigner by = signer();
  const CallRecord call = returnCall(VAULT_ID, DepositReturn{3, 400});
  auto packed = buildRecord(rules, std::string(32, '\x01'), by, call, NOW_S);
  ASSERT_TRUE(packed) << packed.error().message;

  const Ledger::TxProgramCall tx = callIn(packed.value(), by);
  EXPECT_EQ(tx.fromWalletId, by.account);
  EXPECT_EQ(tx.toWalletId, VAULT_ID);
  EXPECT_EQ(tx.method, ledger::program::vault::M_RETURN);
  EXPECT_EQ(tx.amount, 0u);
  EXPECT_EQ(returnOf(tx.meta).value(), (DepositReturn{3, 400}));
  EXPECT_EQ(tx.idempotentId, recordId(RecordKind::Return, {VAULT_ID, 3}));
  EXPECT_EQ(tx.validationTsMin, NOW_S - 60);
  EXPECT_EQ(tx.validationTsMax, NOW_S - 60 + 3600);

  Ledger::TxProgramCall unpriced = tx;
  unpriced.fee = 0;
  const auto size = ledger::minimumFeeFor(rules.configs.at(0), Ledger::TypedTx(unpriced));
  ASSERT_TRUE(size);
  EXPECT_EQ(tx.fee, size.value() + RETURN_COST) << "the size fee and the method's cost";
}

TEST(RecordsTest, WithAChangePendingTheFeeIsTheLarger) {
  const auto rules = recordRulesOf(genesisOf(configWith(3600, RETURN_COST), configWith(3600, 50))).value();
  const LedgerSigner by = signer();
  auto packed = buildRecord(rules, std::string(32, '\x01'), by, returnCall(VAULT_ID, DepositReturn{3, 400}), NOW_S);
  ASSERT_TRUE(packed) << packed.error().message;
  Ledger::TxProgramCall tx = callIn(packed.value(), by);
  const uint64_t fee = tx.fee;
  tx.fee = 0;
  EXPECT_EQ(fee, ledger::minimumFeeFor(rules.configs.at(1), Ledger::TypedTx(tx)).value() + 50);
}

TEST(RecordsTest, ACommitmentIsBuiltForItsPeriodAndReadBack) {
  const auto rules = recordRulesOf(genesisOf(configWith(3600, RETURN_COST))).value();
  const LedgerSigner by = signer();
  const Commitment c{4, std::string(32, '\x7e'), 12'345, 3, 17, false, 6};
  auto packed = buildRecord(rules, std::string(32, '\x01'), by, commitCall(SERIES_ID, c), NOW_S);
  ASSERT_TRUE(packed) << packed.error().message;

  const Ledger::TxProgramCall tx = callIn(packed.value(), by);
  EXPECT_EQ(tx.toWalletId, SERIES_ID);
  EXPECT_EQ(tx.method, ledger::program::series::M_COMMIT);
  EXPECT_EQ(commitmentOf(tx.meta).value(), c);
  EXPECT_EQ(tx.idempotentId, recordId(RecordKind::Commit, {SERIES_ID, 4}));
  auto decoded = ledger::program::series::Commit::decode(tx.meta);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(decoded.value().period, 4u) << "the period it commits, which the series checks is the one due (PG049)";
}

TEST(RecordsTest, AdaptersRefuseOtherBytes) {
  EXPECT_FALSE(returnOf("x"));
  EXPECT_FALSE(commitmentOf(""));
}
