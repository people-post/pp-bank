// The bank's mesh peer (BankNode): a real mesh on loopback UDP.

#include "TestBank.h"

#include "bank/host/BankNode.h"
#include "bank/host/DataFolder.h"
#include "bank/host/Host.h"
#include "bank/host/Teller.h"

#include "common/metrics/MetricsRegistry.h"

#include "common/ValueJson.h"

#include <client.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <memory>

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
  auto owned = std::make_unique<Teller>(std::move(bank.value()), [] { return int64_t{20'000}; });
  Teller& teller = *owned;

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

  owned.reset(); // the journal closes before its files go (Windows refuses to remove an open file)
  for (const char* suffix : {"", "-wal", "-shm"}) {
    std::filesystem::remove(path.string() + suffix);
  }
}

TEST(HostStartTest, TheBinarysPiecesStartTogether) {
  const auto dir = std::filesystem::temp_directory_path() / "pp_bank_host_start";
  std::filesystem::remove_all(dir);
  HostConfig config;
  config.dataDir = dir.string();
  config.http.base = "/bank";
  config.mesh.reachabilityProbe = false;
  config.status = StatusOptions{};
  config.book.series = SERIES;
  config.book.vault = VAULT;
  config.book.cap = 5000;
  config.book.periodSlots = 100;
  config.book.clock = SlotClock{0, 1000};
  std::string audience;
  {
    auto host = Host::start(config);
    ASSERT_TRUE(host) << host.error().message;
    EXPECT_FALSE(host.value()->ampAddress().empty());
    EXPECT_FALSE(host.value()->statusEndpoint().empty());

    httplib::Client client("127.0.0.1", host.value()->httpPort());
    auto described = client.Post("/bank/describe", "{}", "application/json");
    ASSERT_TRUE(described);
    EXPECT_EQ(described->status, 200);
    auto body = common::ParseObject(described->body);
    ASSERT_TRUE(body) << described->body;
    EXPECT_EQ(body.value().getString("audience"), host.value()->audience());
    audience = host.value()->audience();

    EXPECT_FALSE(Host::start(config)) << "one process per data folder";
  }
  auto again = Host::start(config);
  ASSERT_TRUE(again) << "the lock goes with the host: " << again.error().message;
  again.value().reset();
  auto folder = DataFolder::open(dir.string());
  ASSERT_TRUE(folder);
  EXPECT_EQ(audienceOf(folder.value()->seeds().transport).value(), audience) << "the transport seed's PeerId";
  folder.value().reset();
  std::filesystem::remove_all(dir);
}
