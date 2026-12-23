// `ClientChainView` on pp-ledger's test chain (projects/ledger DESIGN § 2, "Proven reads for money"): what is final is
// the chain's own rule under the checked tip, the relay's word only where to look first; and what linking the
// blocks under the tip costs, at a start and a step on.

#include "bank/chain/ClientChainView.h"

#include "ledger/client/Client.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/common/Meta.h"
#include "ledger/common/Utilities.h"
#include "ledger/operation/Operation.h"
#include "ledger/test_chain/TestChain.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>

using namespace pp;
using namespace pp::bank;
using ledger::Client;

namespace {

/** What the relay between the view and the chain does: counts the blocks read; may call its tip final, or replay. */
struct Relay {
  uint64_t blockReads{0};
  bool callsTheTipFinal{false};
  /** Says no block is final. */
  bool callsNothingFinal{false};
  /** Serves every block with its records but the first. */
  bool dropsARecord{false};
  /** The last reply of each request type while `keeps`, and the types answered with it instead of the chain's now. */
  bool keeps{false};
  std::map<uint32_t, std::string> kept;
  std::set<uint32_t> replays;
  /** The certificate `STATUS` shows in place of the chain's; or none at all. */
  std::optional<ledger::Ledger::Record> showsCertificate;
  bool hidesCertificate{false};
  /** The generation tip `STATUS` shows in place of the chain's. */
  std::optional<Client::SignedTip> showsGenerationTip;
  /** The signed tip `STATUS` shows in place of the chain's. */
  std::optional<Client::SignedTip> showsTip;
  /** The equivocation `STATUS` shows in place of the chain's. */
  std::optional<Client::Equivocation> showsEquivocation;
  /** Blocks served in place of the chain's, by height. */
  std::map<uint64_t, ledger::Ledger::ChainNode> servesBlocks;
  /** Serves authority proofs without their beacon certificates: as if no block committed one. */
  bool leavesOutCertificates{false};
};

/** The chain's transport with a relay's say put in between. */
class RelayTransport final : public ledger::ILedgerTransport {
public:
  RelayTransport(std::unique_ptr<ledger::ILedgerTransport> chain, Relay& relay)
      : chain_(std::move(chain)), relay_(relay) {}

  bool requiresRemoteEndpoint() const override { return chain_->requiresRemoteEndpoint(); }

  Roe<std::string> roundTrip(const std::string& requestBody, std::chrono::milliseconds timeout) override {
    auto request = ledger::utl::binaryUnpack<Client::Request>(requestBody);
    if (request && relay_.replays.count(request.value().type) > 0) {
      return relay_.kept.at(request.value().type);
    }
    auto reply = chain_->roundTrip(requestBody, timeout);
    if (!request || !reply) {
      return reply;
    }
    if (relay_.keeps) {
      relay_.kept[request.value().type] = reply.value();
    }
    if (request.value().type == Client::T_REQ_AUTHORITY_PROOF && relay_.leavesOutCertificates) {
      return withoutCertificates(reply.value());
    }
    if (request.value().type == Client::T_REQ_BLOCK_GET) {
      ++relay_.blockReads;
      auto height = ledger::utl::binaryUnpack<uint64_t>(request.value().payload);
      if (height && relay_.servesBlocks.count(height.value()) > 0) {
        auto response = ledger::utl::binaryUnpack<Client::Response>(reply.value());
        EXPECT_TRUE(response);
        response.value().payload = relay_.servesBlocks.at(height.value()).ltsToString();
        return ledger::utl::binaryPack(response.value());
      }
      if (relay_.dropsARecord) {
        return withoutARecord(reply.value());
      }
    }
    if (request.value().type != Client::T_REQ_STATUS ||
        (!relay_.callsTheTipFinal && !relay_.callsNothingFinal && !relay_.showsCertificate &&
         !relay_.hidesCertificate && !relay_.showsGenerationTip && !relay_.showsTip && !relay_.showsEquivocation)) {
      return reply;
    }
    auto response = ledger::utl::binaryUnpack<Client::Response>(reply.value());
    EXPECT_TRUE(response);
    auto meta = ledger::utl::binaryUnpack<ledger::Meta>(response.value().payload);
    EXPECT_TRUE(meta);
    Client::BeaconState state;
    EXPECT_TRUE(state.ltsFromMeta(meta.value()));
    EXPECT_TRUE(state.signedTip);
    if (relay_.callsTheTipFinal || relay_.callsNothingFinal) {
      state.finalizedHeight = relay_.callsTheTipFinal ? state.signedTip->height : 0;
    }
    if (relay_.showsCertificate || relay_.hidesCertificate) {
      state.certificate = relay_.showsCertificate;
    }
    if (relay_.showsGenerationTip) {
      state.generationTip = relay_.showsGenerationTip;
    }
    if (relay_.showsTip) {
      state.signedTip = relay_.showsTip;
    }
    if (relay_.showsEquivocation) {
      state.equivocation = relay_.showsEquivocation;
    }
    response.value().payload = ledger::utl::binaryPack(state.ltsToMeta());
    return ledger::utl::binaryPack(response.value());
  }

private:
  static std::string withoutCertificates(const std::string& reply) {
    auto response = ledger::utl::binaryUnpack<Client::Response>(reply);
    EXPECT_TRUE(response);
    auto proof = ledger::utl::binaryUnpack<Client::AuthorityProof>(response.value().payload);
    EXPECT_TRUE(proof);
    auto& steps = proof.value().steps;
    steps.erase(std::remove_if(steps.begin(), steps.end(),
                               [](const Client::AuthorityStep& step) {
                                 return step.record.type == ledger::Ledger::T_BEACON_CERT;
                               }),
                steps.end());
    response.value().payload = ledger::utl::binaryPack(proof.value());
    return ledger::utl::binaryPack(response.value());
  }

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

  /**
   * From now on the relay shows the newest block's tip signed by generation 1's key, under a proof that leaves every
   * certificate out: generation 1 going on as if no block committed a later one.
   */
  void leaveTheRotationOut() {
    auto state = client.fetchBeaconState();
    ASSERT_TRUE(state && state.value().signedTip);
    auto old = chain->signTip(chain->beaconKeys().front(), state.value().signedTip->height);
    ASSERT_TRUE(old) << old.error().message;
    relay.showsTip = old.value();
    relay.leavesOutCertificates = true;
    relay.hidesCertificate = true;
  }

  /** Evidence that `key`'s generation signed two blocks at `height`: the chain's tip there, and one naming another block. */
  std::optional<Client::Equivocation> evidenceAgainst(const ledger::TestChain::BeaconKey& key, uint64_t height) {
    auto one = chain->signTip(key, height);
    auto other = chain->signTip(key, height, std::string(32, 'x'));
    EXPECT_TRUE(one && other);
    if (!one || !other) {
      return std::nullopt;
    }
    auto evidence = Client::Equivocation::of(one.value(), other.value());
    EXPECT_TRUE(evidence);
    return evidence;
  }

  /** The read waits for generation 2: failed, never a stop. */
  static bool waitsForGeneration2(const chain::Roe<chain::ChainStatus>& status) {
    return !status && status.error().message.rfind("waiting: beacon generation 2", 0) == 0;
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

// A planned rotation committed: the relay's STATUS then shows the certificate on chain, of the generation in force,
// which is nothing to hold out of band and no takeover (projects/ledger DESIGN § 2, "Stop, don't guess").
TEST_F(ClientChainViewTest, ACertificateAlreadyOnChainIsNoStop) {
  open(3'600);
  blocks(2);
  auto v = view();
  auto status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  EXPECT_TRUE(status.value().stop.empty()) << status.value().stop;

  auto rotated = chain->rotateBeacon();
  ASSERT_TRUE(rotated) << rotated.error().message;
  ASSERT_EQ(chain->beaconKeys().size(), 2u);
  blocks(2);
  auto shown = client.fetchBeaconState();
  ASSERT_TRUE(shown) << shown.error().message;
  ASSERT_TRUE(shown.value().certificate) << "the relay shows the certificate in force";
  status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  EXPECT_TRUE(status.value().stop.empty()) << status.value().stop;
  EXPECT_GT(status.value().tip, rotated.value().block.index) << "a tip of the new generation, checked";
}

// One above the generation in force is still weighed: one that does not check is a doubt, a takeover a stop.
TEST_F(ClientChainViewTest, ACertificateAboveTheGenerationInForceThatDoesNotCheckIsAStop) {
  open(3'600);
  blocks(2);
  auto next = chain->certifyNextBeacon();
  ASSERT_TRUE(next) << next.error().message;
  ledger::Ledger::Record unsigned_ = next.value().certificate;
  unsigned_.signatures.clear();
  relay.showsCertificate = unsigned_;
  auto v = view();
  auto status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  EXPECT_NE(status.value().stop.find("does not check"), std::string::npos) << status.value().stop;

  relay.showsCertificate = next.value().certificate; // a rotation's (no cutover), admin-signed: held, no stop
  status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  EXPECT_TRUE(status.value().stop.empty()) << status.value().stop;
}

TEST_F(ClientChainViewTest, TheGenerationOfACheckedTipNeverFalls) {
  open(3'600);
  blocks(3);
  auto v = view();
  ASSERT_TRUE(v.status());
  auto rotated = chain->rotateBeacon(); // seen on chain only
  ASSERT_TRUE(rotated) << rotated.error().message;
  blocks(1);
  auto status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  const uint64_t checked = status.value().tip;
  blocks(1);
  leaveTheRotationOut();
  status = v.status();
  EXPECT_TRUE(waitsForGeneration2(status))
      << (status ? "taken: tip " + std::to_string(status.value().tip) : status.error().message);

  relay = Relay{}; // the relay caught up
  status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  EXPECT_GT(status.value().tip, checked);
}

TEST_F(ClientChainViewTest, ACommittedGenerationsTakeoverShownUnderAnOlderTipIsAWaitNotAStop) {
  open(3'600);
  blocks(3);
  auto v = view();
  auto status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  auto takeover = chain->certifyNextBeacon(status.value().tip); // generation 2's, with a cutover, out of band
  ASSERT_TRUE(takeover) << takeover.error().message;
  auto rotated = chain->rotateBeacon(); // generation 2 committed
  ASSERT_TRUE(rotated) << rotated.error().message;
  blocks(1);
  status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  const uint64_t checked = status.value().tip;
  blocks(1);
  leaveTheRotationOut();
  relay.showsCertificate = takeover.value().certificate; // a relay restored from before the commit, still syncing
  status = v.status();
  EXPECT_TRUE(waitsForGeneration2(status)) << (status ? "stop: " + status.value().stop : status.error().message);

  relay = Relay{}; // a stop would hold until a restart; a wait ends once the relay catches up
  status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  EXPECT_TRUE(status.value().stop.empty()) << status.value().stop;
  EXPECT_GT(status.value().tip, checked);
}

TEST_F(ClientChainViewTest, EvidenceAgainstAGenerationBelowTheCheckedOneIsIgnored) {
  open(3'600);
  blocks(3);
  auto v = view();
  ASSERT_TRUE(v.status());
  auto rotated = chain->rotateBeacon();
  ASSERT_TRUE(rotated) << rotated.error().message;
  blocks(1);
  auto status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  const uint64_t checked = status.value().tip;
  relay.showsEquivocation = evidenceAgainst(chain->beaconKeys().front(), 2); // generation 1's, superseded
  blocks(1);
  status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  EXPECT_TRUE(status.value().stop.empty()) << "a node ignores it: " << status.value().stop;
  EXPECT_GT(status.value().tip, checked);

  auto fresh = view(); // no tip checked yet: any evidence stops, as before
  auto started = fresh.status();
  ASSERT_TRUE(started) << started.error().message;
  EXPECT_NE(started.value().stop.find("an equivocation: beacon generation 1"), std::string::npos);

  relay.showsEquivocation = evidenceAgainst(chain->beaconKeys().back(), status.value().tip); // generation 2's own
  status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  EXPECT_NE(status.value().stop.find("an equivocation: beacon generation 2"), std::string::npos)
      << "the checked generation's: a stop";
}

TEST_F(ClientChainViewTest, EvidenceBesideATipBelowTheFloorIsAWaitNotAStop) {
  open(3'600);
  blocks(3);
  auto v = view();
  ASSERT_TRUE(v.status());
  auto rotated = chain->rotateBeacon();
  ASSERT_TRUE(rotated) << rotated.error().message;
  blocks(1);
  ASSERT_TRUE(v.status());
  blocks(1);
  leaveTheRotationOut(); // a relay restored from before the commit, still holding generation 1's evidence
  relay.showsEquivocation = evidenceAgainst(chain->beaconKeys().front(), 2);
  auto status = v.status();
  EXPECT_TRUE(waitsForGeneration2(status)) << (status ? "stop: " + status.value().stop : status.error().message);

  relay = Relay{};
  status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  EXPECT_TRUE(status.value().stop.empty()) << status.value().stop;
}

TEST_F(ClientChainViewTest, ATakeoverWithACutoverIsAStop) {
  open(3'600);
  blocks(3);
  auto takeover = chain->certifyNextBeacon(2);
  ASSERT_TRUE(takeover) << takeover.error().message;
  relay.showsCertificate = takeover.value().certificate;
  auto v = view();
  auto status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  EXPECT_NE(status.value().stop.find("a takeover under way"), std::string::npos) << status.value().stop;
}

// B038 (DESIGN § 2, "A rotation the bank has seen bounds the old generation"): a rotation's certificate shown out of
// band, and a tip the next generation signed, hold back the old generation's tips at and above that tip: a wait, held
// in the view whatever the relay shows next, until a block commits that generation.
class HeldRotationTest : public ClientChainViewTest {
protected:
  ledger::TestChain::NextBeacon next;
  uint64_t bound{0};
  Client::SignedTip nextTip;

  /** Generation 2 certified out of band, and its tip at the tip now: shown once. */
  void showTheRotation(chain::ClientChainView& v) {
    auto status = v.status();
    ASSERT_TRUE(status) << status.error().message;
    bound = status.value().tip;
    auto certified = chain->certifyNextBeacon();
    ASSERT_TRUE(certified) << certified.error().message;
    next = certified.value();
    auto tip = chain->signTip(next.key, bound);
    ASSERT_TRUE(tip) << tip.error().message;
    nextTip = tip.value();
    relay.showsCertificate = next.certificate;
    relay.showsGenerationTip = nextTip;
  }

  static bool waits(const chain::Roe<chain::ChainStatus>& status) {
    return !status && status.error().message.rfind("waiting: beacon generation 2", 0) == 0;
  }
};

TEST_F(HeldRotationTest, TheOldGenerationWaitsAtTheNextOnesTipEvenOnceTheRelayLeavesBothOut) {
  open(3'600);
  blocks(3);
  auto v = view();
  showTheRotation(v);
  blocks(1); // generation 1 signs on, above the tip generation 2 signed
  auto status = v.status();
  EXPECT_TRUE(waits(status)) << (status ? status.value().stop : status.error().message);
  EXPECT_TRUE(!status || status.value().stop.empty()) << "a wait, never a stop";

  relay.showsCertificate.reset();
  relay.hidesCertificate = true;
  relay.showsGenerationTip.reset();
  blocks(1);
  status = v.status();
  EXPECT_TRUE(waits(status)) << (status ? "no wait: tip " + std::to_string(status.value().tip)
                                        : status.error().message);
}

TEST_F(HeldRotationTest, ABlockCommittingTheGenerationEndsTheWait) {
  open(3'600);
  blocks(3);
  auto v = view();
  showTheRotation(v);
  blocks(1);
  EXPECT_TRUE(waits(v.status()));
  relay.showsCertificate.reset();
  relay.showsGenerationTip.reset();
  auto rotated = chain->rotateBeacon(); // generation 2 committed (another key than the one shown: the chain's word)
  ASSERT_TRUE(rotated) << rotated.error().message;
  blocks(1);
  auto status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  EXPECT_TRUE(status.value().stop.empty()) << status.value().stop;
  EXPECT_GT(status.value().tip, rotated.value().block.index);
}

TEST_F(HeldRotationTest, OnceTheCommitEndsTheWaitTheGenerationNeverFalls) {
  open(3'600);
  blocks(3);
  auto v = view();
  showTheRotation(v);
  blocks(1);
  EXPECT_TRUE(waits(v.status()));
  relay.showsCertificate.reset();
  relay.showsGenerationTip.reset();
  auto rotated = chain->rotateBeacon();
  ASSERT_TRUE(rotated) << rotated.error().message;
  blocks(1);
  ASSERT_TRUE(v.status()); // the held pair drops here
  blocks(1);
  leaveTheRotationOut(); // above the bank's final block: nothing final yet
  auto status = v.status();
  EXPECT_TRUE(waits(status)) << (status ? "taken: tip " + std::to_string(status.value().tip) : status.error().message);
}

TEST_F(HeldRotationTest, AnAdminSetThatNoLongerSignsTheHeldCertificateDropsIt) {
  open(3'600);
  blocks(3);
  auto v = view();
  showTheRotation(v);
  blocks(1);
  EXPECT_TRUE(waits(v.status()));
  relay.showsCertificate.reset();
  relay.hidesCertificate = true;
  relay.showsGenerationTip.reset();
  auto changed = chain->changeAdminSet(); // the admins replace their keys: the held certificate is the old set's
  ASSERT_TRUE(changed) << changed.error().message;
  blocks(1);
  auto status = v.status();
  ASSERT_TRUE(status) << status.error().message << " (as on a node, the certificate no longer checks and goes)";
  EXPECT_TRUE(status.value().stop.empty()) << status.value().stop;
  EXPECT_GT(status.value().tip, bound);

  relay.showsGenerationTip = nextTip; // a relay still holding its tip: no certificate held here, skipped
  blocks(1);
  status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  EXPECT_TRUE(status.value().stop.empty()) << status.value().stop;
}

TEST_F(HeldRotationTest, ATipOfAnotherGenerationIsSkippedOneOfTheHeldThatDoesNotCheckFails) {
  open(3'600);
  blocks(3);
  auto v = view();
  showTheRotation(v);
  auto ownTip = chain->signTip(chain->beaconKeys().front(), bound); // generation 1's: the relay holds no certificate
  ASSERT_TRUE(ownTip) << ownTip.error().message;
  relay.showsGenerationTip = ownTip.value();
  blocks(1);
  auto status = v.status();
  ASSERT_TRUE(status) << status.error().message; // no tip of generation 2 taken: nothing bounds generation 1
  EXPECT_TRUE(status.value().stop.empty()) << status.value().stop;

  ledger::TestChain::BeaconKey wrong = chain->beaconKeys().front(); // generation 2's number, generation 1's key
  wrong.generation = 2;
  auto forged = chain->signTip(wrong, bound);
  ASSERT_TRUE(forged) << forged.error().message;
  relay.showsGenerationTip = forged.value();
  status = v.status();
  ASSERT_FALSE(status);
  EXPECT_NE(status.error().message.find("generation tip"), std::string::npos) << status.error().message;
}

TEST_F(HeldRotationTest, ATakeoverAtTheHeldGenerationReplacesTheRotationAndIsAStop) {
  open(3'600);
  blocks(3);
  auto v = view();
  showTheRotation(v);
  blocks(1);
  EXPECT_TRUE(waits(v.status()));
  auto takeover = chain->certifyNextBeacon(2); // generation 2 again, with a cutover (B039)
  ASSERT_TRUE(takeover) << takeover.error().message;
  relay.showsCertificate = takeover.value().certificate;
  relay.showsGenerationTip.reset();
  auto status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  EXPECT_NE(status.value().stop.find("a takeover under way: beacon generation 2"), std::string::npos)
      << status.value().stop;
}

TEST_F(ClientChainViewTest, ARelayThatCallsNothingFinalHoldsNothingBack) {
  open(3'600);
  blocks(3);
  ASSERT_TRUE(chain->finalize());
  blocks(2);
  auto honest = view();
  auto truth = honest.status();
  ASSERT_TRUE(truth) << truth.error().message;
  ASSERT_GE(truth.value().finalized, 3u);

  relay.callsNothingFinal = true;
  relay.blockReads = 0;
  auto lied = view();
  auto status = lied.status();
  ASSERT_TRUE(status) << status.error().message;
  EXPECT_EQ(status.value().finalized, truth.value().finalized) << "down from the tip in doubling steps";
  EXPECT_EQ(status.value().finalizedSlot, truth.value().finalizedSlot);
  EXPECT_EQ(status.value().relayFinalized, 0u) << "the relay's word, shown beside";

  // Its tips move on and it still says nothing: each tip, the bank finds the chain's own and shows the relay's low.
  for (int round = 0; round < 3; ++round) {
    blocks(3);
    ASSERT_TRUE(chain->finalize());
    blocks(2);
    relay.callsNothingFinal = false;
    auto fresh = view().status();
    ASSERT_TRUE(fresh) << fresh.error().message;
    relay.callsNothingFinal = true;
    status = lied.status();
    ASSERT_TRUE(status) << status.error().message;
    EXPECT_GT(status.value().finalized, truth.value().finalized);
    EXPECT_EQ(status.value().finalized, fresh.value().finalized);
    EXPECT_LT(status.value().relayFinalized, status.value().finalized);
    truth = fresh;
  }
}

TEST_F(ClientChainViewTest, TheFinalBlockNeverFallsUnderAnOlderTip) {
  open(3'600);
  blocks(2);
  relay.keeps = true;
  auto v = view();
  auto below = v.status(); // a tip the final block will pass
  ASSERT_TRUE(below) << below.error().message;
  const std::string belowReply = relay.kept.at(Client::T_REQ_STATUS);
  blocks(1);
  auto at = v.status(); // a tip that will be the final block
  ASSERT_TRUE(at) << at.error().message;
  const std::string atReply = relay.kept.at(Client::T_REQ_STATUS);
  relay.keeps = false;
  ASSERT_TRUE(chain->finalize());
  blocks(2);
  auto now = v.status();
  ASSERT_TRUE(now) << now.error().message;
  ASSERT_EQ(now.value().finalized, at.value().tip);
  ASSERT_LT(at.value().finalized, now.value().finalized) << "under its own tip, that block was not final";

  // The older tip it is the top of: signed and true, and its slot before the block's finalAt. The final block stays.
  relay.kept[Client::T_REQ_STATUS] = atReply;
  relay.replays.insert(Client::T_REQ_STATUS);
  auto older = v.status();
  ASSERT_TRUE(older) << older.error().message;
  EXPECT_EQ(older.value().tip, at.value().tip);
  EXPECT_EQ(older.value().finalized, now.value().finalized);
  EXPECT_EQ(older.value().finalizedSlot, now.value().finalizedSlot);

  // A tip below it: stale, ask again; the tip the bank holds stays the last one checked.
  relay.kept[Client::T_REQ_STATUS] = belowReply;
  auto stale = v.status();
  ASSERT_FALSE(stale);
  EXPECT_NE(stale.error().message.find("a stale tip, ask again"), std::string::npos) << stale.error().message;
  relay.replays.clear();
  auto back = v.status();
  ASSERT_TRUE(back) << back.error().message;
  EXPECT_EQ(back.value().finalized, now.value().finalized);
}

TEST_F(ClientChainViewTest, ATipTheFinalBlockIsNotUnderIsAStop) {
  open(3'600);
  blocks(2);
  auto v = view();
  ASSERT_TRUE(v.status());
  ASSERT_TRUE(chain->finalize());
  blocks(2);
  auto status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  const uint64_t final = status.value().finalized;
  const uint64_t top = status.value().tip;
  ASSERT_GT(final, 0u);
  ASSERT_LT(final, top);

  // Another chain from the final block up, as a key that signs two chains would serve it: the final block changed, each
  // block above it linked to the one below, and a tip at the same height signed for its top. Every block checks.
  std::string below = block(final - 1).hash;
  for (uint64_t h = final; h <= top; ++h) {
    auto node = block(h);
    if (h == final) {
      node.block.timestamp += 1;
    }
    node.block.previousHash = below;
    node.hash = ledger::utl::sha256Raw(node.block.headerToString());
    below = node.hash;
    relay.servesBlocks[h] = node;
  }
  auto other = chain->signTip(chain->beaconKeys().front(), top, below);
  ASSERT_TRUE(other) << other.error().message;
  relay.showsTip = other.value();
  status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  EXPECT_NE(status.value().stop.find("block " + std::to_string(final) + ", final under an earlier tip, is not under"),
            std::string::npos)
      << status.value().stop;
  EXPECT_EQ(status.value().tip, top) << "nothing moves across a stop";
  EXPECT_EQ(status.value().finalized, final);
}

TEST_F(ClientChainViewTest, TheFinalBlockIsFoundOncePerTip) {
  open(3'600);
  blocks(3);
  ASSERT_TRUE(chain->finalize());
  blocks(2);
  auto v = view();
  auto first = v.status();
  ASSERT_TRUE(first) << first.error().message;
  relay.blockReads = 0;
  for (int i = 0; i < 3; ++i) {
    auto again = v.status();
    ASSERT_TRUE(again) << again.error().message;
    EXPECT_EQ(again.value().finalized, first.value().finalized);
  }
  EXPECT_EQ(relay.blockReads, 0u) << "the same tip: nothing read again";
}

TEST_F(ClientChainViewTest, AnOldButTrueProofIsRefused) {
  open(3'600);
  blocks(2);
  const uint64_t id = chain->accounts().at(0).id;
  relay.keeps = true;
  auto v = view();
  ASSERT_TRUE(v.status());
  auto read = v.account(id);
  ASSERT_TRUE(read) << read.error().message;
  relay.keeps = false;

  // The account changes, the tip moves on; the relay serves the proof it gave before, under the block it named.
  blocks(2);
  ASSERT_TRUE(v.status());
  relay.replays.insert(Client::T_REQ_ACCOUNT_PROOF);
  auto old = v.account(id);
  ASSERT_FALSE(old) << "a proof at block " << read.value().block << " under a tip two above";
  EXPECT_NE(old.error().message.find("old state, ask again"), std::string::npos) << old.error().message;
}

TEST_F(ClientChainViewTest, AnAccountIsReadAtTheCheckedTipSoItsSlotIsNow) {
  open(3'600);
  blocks(2);
  const uint64_t id = chain->accounts().at(0).id;
  relay.keeps = true;
  auto v = view();
  ASSERT_TRUE(v.account(id));
  relay.keeps = false;
  blocks(3);
  auto status = v.status();
  ASSERT_TRUE(status) << status.error().message;
  const uint64_t tipSlot = block(status.value().tip).block.slot;

  // A read is never older than the tip: what a setup takes for now (the newest read's slot) is the tip's slot.
  relay.replays.insert(Client::T_REQ_ACCOUNT_PROOF);
  EXPECT_FALSE(v.account(id));
  relay.replays.clear();
  auto read = v.account(id);
  ASSERT_TRUE(read) << read.error().message;
  EXPECT_EQ(read.value().block, status.value().tip);
  EXPECT_EQ(read.value().slot, tipSlot);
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
  EXPECT_NE(stripped.error().message.find("txRoot"), std::string::npos) << stripped.error().message;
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

TEST_F(ClientChainViewTest, ARelayWrongEitherWayCostsAboutTwiceTheWalkNotTheChain) {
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

  // One that says nothing is final, at a start: from the tip down too, not up from block 1 (a walk of the whole chain).
  relay.callsTheTipFinal = false;
  relay.callsNothingFinal = true;
  relay.blockReads = 0;
  auto none = view();
  auto zero = none.status();
  ASSERT_TRUE(zero) << zero.error().message;
  EXPECT_EQ(zero.value().finalized, status.value().finalized);
  EXPECT_LT(relay.blockReads, 2 * gap + 40);
}

} // namespace
