// `ClientChainView` on pp-ledger's test chain (projects/ledger DESIGN § 2, "Proven reads for money"): what is final is
// the chain's own rule under the checked tip, the relay's word only a hint that can lower it; and what linking the
// blocks under the tip costs, at a start and a step on.

#include "bank/chain/ClientChainView.h"

#include "ledger/client/Client.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/common/Meta.h"
#include "ledger/operation/Operation.h"
#include "ledger/test_chain/TestChain.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

using namespace pp;
using namespace pp::bank;
using ledger::Client;

namespace {

/** What the relay between the view and the chain does: counts the blocks read; may call its tip final. */
struct Relay {
  uint64_t blockReads{0};
  bool callsTheTipFinal{false};
  /** Serves every block with its records but the first. */
  bool dropsARecord{false};
};

/** The chain's transport with a relay's say put in between. */
class RelayTransport final : public ledger::ILedgerTransport {
public:
  RelayTransport(std::unique_ptr<ledger::ILedgerTransport> chain, Relay& relay)
      : chain_(std::move(chain)), relay_(relay) {}

  bool requiresRemoteEndpoint() const override { return chain_->requiresRemoteEndpoint(); }

  Roe<std::string> roundTrip(const std::string& requestBody, std::chrono::milliseconds timeout) override {
    auto request = ledger::utl::binaryUnpack<Client::Request>(requestBody);
    auto reply = chain_->roundTrip(requestBody, timeout);
    if (!request || !reply) {
      return reply;
    }
    if (request.value().type == Client::T_REQ_BLOCK_GET) {
      ++relay_.blockReads;
      if (relay_.dropsARecord) {
        return withoutARecord(reply.value());
      }
    }
    if (request.value().type != Client::T_REQ_STATUS || !relay_.callsTheTipFinal) {
      return reply;
    }
    auto response = ledger::utl::binaryUnpack<Client::Response>(reply.value());
    EXPECT_TRUE(response);
    auto meta = ledger::utl::binaryUnpack<ledger::Meta>(response.value().payload);
    EXPECT_TRUE(meta);
    Client::BeaconState state;
    EXPECT_TRUE(state.ltsFromMeta(meta.value()));
    EXPECT_TRUE(state.signedTip);
    state.finalizedHeight = state.signedTip->height;
    response.value().payload = ledger::utl::binaryPack(state.ltsToMeta());
    return ledger::utl::binaryPack(response.value());
  }

private:
  static std::string withoutARecord(const std::string& reply) {
    auto response = ledger::utl::binaryUnpack<Client::Response>(reply);
    EXPECT_TRUE(response);
    ledger::Ledger::ChainNode node;
    EXPECT_TRUE(node.ltsFromString(response.value().payload));
    auto& records = node.block.records;
    if (!records.empty()) {
      records.erase(records.begin());
    }
    response.value().payload = node.ltsToString();
    return ledger::utl::binaryPack(response.value());
  }

  std::unique_ptr<ledger::ILedgerTransport> chain_;
  Relay& relay_;
};

class ClientChainViewTest : public ::testing::Test {
protected:
  std::unique_ptr<ledger::TestChain> chain;
  Client client;
  Relay relay;
  uint64_t transfers{0};

  void open(uint64_t finalitySeconds) {
    ledger::TestChain::Options options;
    options.finalitySeconds = finalitySeconds;
    options.balance = 100'000'000; // thousands of transfers' fees
    auto made = ledger::TestChain::create(options);
    ASSERT_TRUE(made) << made.error().message;
    chain = std::move(made.value());
    client.setTransport(std::make_unique<RelayTransport>(chain->transport(), relay));
  }

  chain::ClientChainView view() { return chain::ClientChainView(client, chain->genesisHash()); }

  /** `count` blocks, one a slot, each a transfer between the chain's two accounts. */
  void blocks(uint64_t count) {
    namespace op = ledger::operation;
    const auto& from = chain->accounts().at(0);
    for (uint64_t i = 0; i < count; ++i) {
      op::Common common;
      common.networkId = chain->networkId();
      common.genesisHash = chain->genesisHash();
      common.signers.account = from.id;
      common.signers.publicKeys = {from.publicKey};
      common.window = op::windowFrom(chain->now(), 600);
      common.idempotentId = ++transfers;
      common.createdAt = chain->now();
      auto built = op::transfer(common, chain->accounts().at(1).id, 1, 10'000);
      ASSERT_TRUE(built) << built.error().message;
      ASSERT_TRUE(op::sign(built.value(), from.privateKey));
      auto record = op::signedRecord(built.value());
      ASSERT_TRUE(record) << record.error().message;
      ASSERT_TRUE(client.submitTransaction(record.value(), std::chrono::seconds(5)));
      ASSERT_TRUE(chain->step());
    }
  }

  ledger::Ledger::ChainNode block(uint64_t height) {
    auto node = client.fetchBlock(height);
    EXPECT_TRUE(node) << node.error().message;
    return node.value();
  }
};

TEST_F(ClientChainViewTest, ARelayThatCallsItsTipFinalMakesNothingFinalEarly) {
  open(3'600);
  blocks(3);
  relay.callsTheTipFinal = true;
  auto v = view();
  auto status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  const uint64_t tip = status.value().tip;
  ASSERT_GE(tip, 3u);
  EXPECT_LT(status.value().finalized, tip - 2) << "the last three blocks' finalAt is an hour after the tip's slot";

  // Every block final by the chain's clock, but no tip after them: still none of the three.
  ASSERT_TRUE(chain->finalize());
  status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  EXPECT_LT(status.value().finalized, tip - 2);

  // A tip whose slot starts at or after their finalAt (the clock is inside that slot now, so the one after): all three,
  // and the slot is the last one's.
  blocks(2);
  status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  EXPECT_EQ(status.value().finalized, tip);
  EXPECT_EQ(status.value().finalizedSlot, block(tip).block.slot);
}

TEST_F(ClientChainViewTest, ABlockServedWithoutOneOfItsRecordsIsRefused) {
  open(3'600);
  blocks(2);
  auto v = view();
  auto status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  const uint64_t tip = status.value().tip;
  auto whole = v.blocks(tip, 1);
  ASSERT_TRUE(whole) << whole.error().message;
  ASSERT_EQ(whole.value().size(), 1u);
  ASSERT_FALSE(whole.value().front().block.records.empty());

  // The header (so the hash and the links) as it is; a record gone from the body, as a challenge could be.
  relay.dropsARecord = true;
  auto stripped = v.blocks(tip, 1);
  ASSERT_FALSE(stripped);
  EXPECT_NE(stripped.error().message.find("not the ones its header commits"), std::string::npos)
      << stripped.error().message;
}

TEST_F(ClientChainViewTest, AStartLinksFromTheTipDownToTheFinalBlockOnly) {
  // About 2,000 blocks between the final block and the tip (4 hours of 7-second slots), and 1,000 final below them.
  open(4 * 3'600);
  blocks(3'000);
  relay.blockReads = 0;
  auto v = view();
  auto status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  const uint64_t tip = status.value().tip;
  const uint64_t gap = tip - status.value().finalized;
  EXPECT_GT(gap, 2'000u);
  EXPECT_LT(gap, 2'100u);
  EXPECT_LT(relay.blockReads, gap + 10) << "one read a block from the tip down, then the few the status reads";

  // A step on joins the new tip by what is new: no walk again.
  blocks(1);
  relay.blockReads = 0;
  ASSERT_TRUE(v.status());
  EXPECT_LT(relay.blockReads, 10u);

  // Nothing is kept across a restart: a new view walks again.
  relay.blockReads = 0;
  auto again = view();
  ASSERT_TRUE(again.status());
  EXPECT_GT(relay.blockReads, gap);
}

TEST_F(ClientChainViewTest, ARelayWrongByTheWholeGapCostsAboutTwiceTheWalkNotHalfTheChain) {
  // About 500 blocks between the final block and the tip (an hour), 2,500 final below them.
  open(3'600);
  blocks(3'000);
  auto honest = view();
  auto status = honest.status();
  ASSERT_TRUE(status) << status.error().message;
  const uint64_t gap = status.value().tip - status.value().finalized;
  ASSERT_LT(gap, 600u);

  relay.callsTheTipFinal = true;
  relay.blockReads = 0;
  auto lied = view();
  auto low = lied.status();
  ASSERT_TRUE(low) << low.error().message;
  EXPECT_EQ(low.value().finalized, status.value().finalized);
  // Down from the tip in doubling steps: at most about twice the gap; halving from block 0 would link half the chain.
  EXPECT_LT(relay.blockReads, 2 * gap + 40);
  EXPECT_LT(relay.blockReads, status.value().tip / 2);
}

} // namespace
