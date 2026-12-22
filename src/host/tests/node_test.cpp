// The bank's mesh peer (BankNode): a real mesh on loopback UDP.

#include "TestBank.h"

#include "bank/host/BankNode.h"
#include "bank/host/DataFolder.h"
#include "bank/host/Teller.h"

#include "common/metrics/MetricsRegistry.h"

#include <gtest/gtest.h>

#include <filesystem>

using namespace pp;
using namespace pp::bank::engine;
using namespace pp::bank::engine::test_bank;
using namespace pp::bank::host;

TEST(BankNodeTest, ItServesUnderTheBanksAudience) {
  const std::string seed(32, '\x41');
  const auto audience = audienceOf(seed);
  ASSERT_TRUE(audience) << audience.error().message;

  const auto path = std::filesystem::temp_directory_path() / "pp_bank_node_test.sqlite";
  for (const char* suffix : {"", "-wal", "-shm"}) {
    std::filesystem::remove(path.string() + suffix);
  }
  auto journal = Journal::open(path.string());
  ASSERT_TRUE(journal);
  BankConfig config;
  config.audience = audience.value();
  const auto receipt = person('\x55');
  config.receiptPublicKey = receipt.publicKey;
  config.receiptSecretKey = receipt.secretKey;
  auto bank = Bank::open(config, makeBook(), std::move(journal.value()));
  ASSERT_TRUE(bank) << bank.error().message;
  Teller teller(std::move(bank.value()), [] { return int64_t{20'000}; });

  {
    BankNode node;
    MeshOptions options;
    options.reachabilityProbe = false;
    const auto started = node.start(options, seed, teller);
    ASSERT_TRUE(started) << started.error().message;
    EXPECT_EQ(node.peerId(), audience.value());
    EXPECT_FALSE(node.listenAddress().empty());
    EXPECT_FALSE(node.start(options, seed, teller)) << "once";
    const auto metrics = MetricsRegistry::Global().RenderPrometheus();
    EXPECT_NE(metrics.find("pp_amp_channels_open"), std::string::npos) << "the mesh's operator metrics";
    node.stop();
    EXPECT_TRUE(node.peerId().empty());
  }

  BankNode other;
  EXPECT_FALSE(other.start(MeshOptions{}, std::string(32, '\x42'), teller)) << "another key isn't the audience";

  for (const char* suffix : {"", "-wal", "-shm"}) {
    std::filesystem::remove(path.string() + suffix);
  }
}
