// The bank's mesh peer (BankNode): a real mesh on loopback UDP.

#include "TestBank.h"

#include "bank/host/BankNode.h"
#include "bank/host/DataFolder.h"
#include "bank/host/Host.h"
#include "bank/host/LedgerLink.h"
#include "bank/host/Teller.h"

#include "common/metrics/MetricsRegistry.h"

#include "amp/L1/Types.h"
#include "amp/L3/ChannelPolicy.h"
#include "amp/link/AdpMultiaddr.h"
#include "common/ValueJson.h"

#include <client.h>
#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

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

    // Another node calls it over loopback UDP: the handshake takes the bank's proof made by its mesh's device signer.
    BankNode customer;
    const auto ready = customer.startMesh(options, std::string(32, '\x44'));
    ASSERT_TRUE(ready) << ready.error().message;
    auto guest = customer.ampGuest();
    ASSERT_TRUE(guest);
    // It listens on every address; a dial goes to the loopback one of its family (macOS doesn't dial the wildcard).
    const auto listening = amp::ParseAdpMultiaddr(node.listenAddress());
    ASSERT_TRUE(listening) << node.listenAddress();
    std::array<uint8_t, 16> v6Loopback{};
    v6Loopback[15] = 1;
    const auto loopback = listening->endpoint.family == adp::IpEndpoint::Family::V4
                              ? adp::IpEndpoint::V4(127, 0, 0, 1, listening->endpoint.port)
                              : adp::IpEndpoint::V6(v6Loopback, listening->endpoint.port);
    const auto dial = amp::FormatAdpMultiaddr(loopback, node.peerId());
    ASSERT_TRUE(dial) << dial.error().message;
    const auto registered = guest->RegisterEndpoint("bank", dial.value());
    ASSERT_TRUE(registered) << registered.error().message;
    auto policy = amp::ControlJsonChannelPolicy(std::chrono::milliseconds{0});
    policy.read_once = false;
    struct Call {
      std::mutex lock;
      std::optional<amp::PortOpenRoe> opened;
      std::string answer;
    };
    auto call = std::make_shared<Call>();
    amp::PortHandlers handlers;
    handlers.on_frame = [call](Roe<std::vector<uint8_t>> frame) {
      if (frame) {
        std::lock_guard<std::mutex> held(call->lock);
        call->answer.assign(frame->begin(), frame->end());
      }
      return true;
    };
    const auto port = guest->Port(std::string(AMP_PROTOCOL), policy);
    port->Open("bank", std::chrono::seconds(10), std::move(handlers), [call](amp::PortOpenRoe opened) {
      std::lock_guard<std::mutex> held(call->lock);
      if (opened) {
        const std::string describe = R"({"call":"describe","request":{}})";
        (void)opened->session->Send(std::vector<uint8_t>(describe.begin(), describe.end()));
      }
      call->opened = std::move(opened);
    });
    std::string answer;
    for (int i = 0; i < 1500 && answer.empty(); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      std::lock_guard<std::mutex> held(call->lock);
      if (call->opened && !*call->opened) {
        break;
      }
      answer = call->answer;
    }
    {
      std::lock_guard<std::mutex> held(call->lock);
      ASSERT_TRUE(call->opened && *call->opened)
          << (call->opened ? call->opened->error().message : "no answer to the open");
    }
    const auto described = common::ParseObject(answer);
    ASSERT_TRUE(described) << answer;
    EXPECT_EQ(described.value().getString("audience"), audience.value());
    customer.stop();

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

TEST(HostStartTest, ABoundHostReadsThroughItsLinkAndStopsWithAReadInFlight) {
  const auto dir = std::filesystem::temp_directory_path() / "pp_bank_host_bound";
  std::filesystem::remove_all(dir);
  HostConfig config;
  config.dataDir = dir.string();
  config.mesh.reachabilityProbe = false;
  config.status = StatusOptions{};
  config.book.series = SERIES;
  config.book.vault = VAULT;
  config.book.periodSlots = 100;
  config.book.clock = SlotClock{0, 1000};
  // A relay that never answers: every read fails and is tried again, none stops the link.
  const std::string relay = "/ip4/127.0.0.1/udp/9/adp/" + std::to_string(pp::adp::kWireVersion) + "/p2p/" +
                            audienceOf(std::string(32, '\x43')).value();
  config.ledger = LedgerSettings{relay, std::string(64, 'a'), std::chrono::milliseconds(20)};
  ASSERT_TRUE(checkHostConfig(config));
  {
    auto host = Host::start(config);
    ASSERT_TRUE(host) << host.error().message;
    ASSERT_NE(host.value()->ledger(), nullptr);
    EXPECT_TRUE(
        host.value()->teller().withBank([](Bank& bank, int64_t) { return bank.book().config().closesByChain; }));

    const auto endpoint = host.value()->statusEndpoint();
    httplib::Client client("127.0.0.1", std::stoi(endpoint.substr(endpoint.rfind(':') + 1)));
    auto status = client.Get("/status");
    ASSERT_TRUE(status);
    auto body = common::ParseObject(status->body);
    ASSERT_TRUE(body) << status->body;
    const auto ledger = body.value().getObject("ledger");
    ASSERT_NE(ledger, nullptr) << status->body;
    EXPECT_EQ(ledger->getString("relay"), relay);
    EXPECT_EQ(ledger->getString("stop"), "") << status->body;

    // A read is in flight to the silent relay now: the host stops without waiting out more than its timeout.
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const auto stopping = std::chrono::steady_clock::now();
    host.value().reset();
    EXPECT_LT(std::chrono::steady_clock::now() - stopping, std::chrono::seconds(15));
  }
  std::filesystem::remove_all(dir);
}
