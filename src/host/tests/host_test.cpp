// The host's bindings, each a customer's full round trip: a signed call from the client's side, over HTTP or Amp, into
// the engine, and the receipt it answers checked by the client (pp-specs contracts/bank CALLS § Bindings).

#include "TestBank.h"

#include "bank/contract/Encoding.h"
#include "bank/host/AmpBinding.h"
#include "bank/host/HttpBinding.h"
#include "bank/host/Teller.h"
#include "bank/host/Ticker.h"

#include "amp/L1/Clock.h"
#include "amp/L1/MemoryDatagramIo.h"
#include "amp/L3/ChannelPolicy.h"
#include "amp/link/AdpMultiaddr.h"
#include "amp/link/AmpStack.h"
#include "amp/link/PeerId.h"
#include "common/ValueJson.h"

#include <client.h>
#include <gtest/gtest.h>
#include <sodium.h>

#include <chrono>
#include <filesystem>
#include <optional>
#include <thread>

using namespace pp;
using namespace pp::bank::engine;
using namespace pp::bank::engine::test_bank;
using namespace pp::bank::host;
using pp::bank::contract::BalanceFields;
using pp::bank::contract::fromBase64Url;
using pp::bank::contract::OpenFields;
using pp::bank::contract::TransferFields;

namespace {

constexpr int64_t NOW = 20'000;

/** A bank over a journal file of the test's own, its teller, and the people who call it. */
class HostTest : public ::testing::Test {
protected:
  Person receiptKey = person('\x55');
  Person alice = person('\x21');
  Person bob = person('\x22');
  std::filesystem::path path =
      std::filesystem::temp_directory_path() /
      (std::string("pp_bank_host_") + ::testing::UnitTest::GetInstance()->current_test_info()->name() + ".sqlite");
  std::unique_ptr<Teller> teller;

  void TearDown() override {
    teller.reset();
    removeFiles();
  }

  void removeFiles() {
    for (const char* suffix : {"", "-wal", "-shm"}) {
      std::filesystem::remove(path.string() + suffix);
    }
  }

  void openBank(const std::string& audience) {
    removeFiles();
    auto journal = Journal::open(path.string());
    ASSERT_TRUE(journal);
    BankConfig config;
    config.audience = audience;
    config.receiptPublicKey = receiptKey.publicKey;
    config.receiptSecretKey = receiptKey.secretKey;
    config.network = "testnet";
    auto opened = Bank::open(config, makeBook(), std::move(journal.value()));
    ASSERT_TRUE(opened) << opened.error().message;
    teller = std::make_unique<Teller>(std::move(opened.value()), [] { return NOW; });
  }

  static std::string typed(const Person& who) { return std::string(1, '\x01') + who.publicKey; }

  std::string signedBy(const Person& who, CallFields fields) {
    SignedCall c{teller->audience(), who.id, std::move(fields), NOW};
    EXPECT_TRUE(c.sign(who.secretKey));
    return c.toJson();
  }

  TransferFields transfer(uint64_t credited) {
    auto leaf = teller->withBank([&](Bank& bank, int64_t) { return bank.book().account(alice.id)->leaf; });
    leaf.bringTo(0);
    return TransferFields{
        "t", bob.id, credited, filled('\x61'),
        authorize(alice, leaf, credited + 2, owned::creditPurposeToClaim(bob.id.bytes(), credited, filled('\x61')))};
  }

  void deposit(const Person& who, uint64_t amount) {
    ASSERT_TRUE(teller->withBank([&](Bank& bank, int64_t now) { return bank.deposit(who.id, 1, amount, now); }));
  }

  static common::Object json(const std::string& text) {
    auto parsed = common::ParseObject(text);
    EXPECT_TRUE(parsed) << text;
    return parsed ? parsed.value() : common::Object();
  }

  /** The client's check of a transfer's answer: its own leg, signed by the bank's receipt key. */
  void expectReceipt(const std::string& answer) {
    const auto r = json(answer);
    auto entry = pp::bank::contract::Entry::decode(*fromBase64Url(r.getString("entry").value_or("")));
    ASSERT_TRUE(entry) << answer;
    const auto* legs = r.getArray("legs");
    ASSERT_TRUE(legs);
    ASSERT_EQ(legs->elements.size(), 1u);
    const auto* leg = common::asObject(legs->elements.front());
    pp::bank::contract::ReceiptLeg checked{
        static_cast<size_t>(*leg->getIf<int64_t>("index")),
        pp::bank::contract::Leg::decode(*fromBase64Url(*leg->getString("leg"))).value(),
        program::Statement::decode(*fromBase64Url(*leg->getString("statement"))).value()};
    EXPECT_TRUE(pp::bank::contract::checkReceiptLeg(*entry, checked, {receiptKey.publicKey}));
  }
};

std::string envelope(const std::string& call, const std::string& request) {
  return R"({"call":")" + call + R"(","request":)" + request + "}";
}

} // namespace

TEST_F(HostTest, ACustomerRoundTripOverHttp) {
  ASSERT_NO_FATAL_FAILURE(openBank("12D3KooWBank"));
  HttpBinding binding(*teller, HttpOptions{"127.0.0.1", 0, "/bank"});
  const auto port = binding.start();
  ASSERT_TRUE(port) << port.error().message;
  httplib::Client client("127.0.0.1", port.value());

  auto post = [&](const std::string& call, const std::string& body) {
    auto res = client.Post("/bank/" + call, body, "application/json");
    EXPECT_TRUE(res);
    return res ? std::make_pair(res->status, res->body) : std::make_pair(0, std::string());
  };
  const auto described = post("describe", "{}");
  EXPECT_EQ(described.first, 200);
  EXPECT_EQ(json(described.second).getString("audience"), "12D3KooWBank");
  ASSERT_EQ(post("open", signedBy(alice, OpenFields{typed(alice), filled('\x31'), ""})).first, 200);
  ASSERT_EQ(post("open", signedBy(bob, OpenFields{typed(bob), filled('\x32'), ""})).first, 200);
  ASSERT_NO_FATAL_FAILURE(deposit(alice, 1000));

  const auto paid = post("transfer", signedBy(alice, transfer(100)));
  ASSERT_EQ(paid.first, 200) << paid.second;
  expectReceipt(paid.second);
  EXPECT_EQ(json(post("balance", signedBy(bob, BalanceFields{})).second).getString("available"), "100");

  // A refusal is its status and code; a call the bank doesn't know answers unsupported.
  const auto refused = post("balance", signedBy(person('\x23'), BalanceFields{}));
  EXPECT_EQ(refused.first, 404);
  EXPECT_EQ(json(refused.second).getString("error"), "unknown_account");
  const auto unknown = post("settle", "{}");
  EXPECT_EQ(unknown.first, 400);
  EXPECT_EQ(json(unknown.second).getString("error"), "unsupported");
  EXPECT_EQ(client.Post("/other/describe", "{}", "application/json")->status, 404) << "only the calls' path";
  binding.stop();
  EXPECT_FALSE(client.Post("/bank/describe", "{}", "application/json")) << "stopped";
}

TEST_F(HostTest, TheAmpEnvelopeIsCheckedBeforeTheCall) {
  ASSERT_NO_FATAL_FAILURE(openBank("12D3KooWBank"));
  const auto error = [&](const std::string& message) {
    return json(AmpBinding::answer(*teller, message)).getString("error").value_or("");
  };
  EXPECT_EQ(error("not json"), "invalid_request");
  EXPECT_EQ(error(R"({"request":{}})"), "invalid_request");
  EXPECT_EQ(error(R"({"call":"describe"})"), "invalid_request");
  EXPECT_EQ(error(R"({"call":"describe","request":"{}"})"), "invalid_request") << "the request is an object";
  EXPECT_EQ(error(envelope("settle", "{}")), "unsupported");
  EXPECT_EQ(json(AmpBinding::answer(*teller, envelope("describe", "{}"))).getString("audience"), "12D3KooWBank");
}

namespace {

/** Two Amp nodes on one memory network, driven by hand: the customer's and the bank's. */
struct AmpPair {
  std::shared_ptr<adp::VirtualClock> clock = std::make_shared<adp::VirtualClock>(1'000'000);
  std::shared_ptr<adp::MemoryDatagramHub> hub = adp::MemoryDatagramIo::MakeHub();
  std::unique_ptr<amp::AmpStack> customer;
  std::unique_ptr<amp::AmpStack> bank;

  static std::unique_ptr<amp::AmpStack> node(AmpPair& pair, const adp::IpEndpoint& at) {
    auto keys = crypto::MlDsa::GenerateKeyPair();
    EXPECT_TRUE(keys);
    amp::MshIdentity identity{keys->secret_key, keys->public_key};
    amp::PeerLinkConfig links;
    links.peer_id_from_identity = amp::PeerIdFromIdentityKey;
    auto stack = amp::AmpStack::Create(std::make_shared<adp::MemoryDatagramIo>(pair.hub, at), pair.clock,
                                       {identity, amp::PeerIdFromIdentityKey(keys->public_key), links});
    EXPECT_TRUE(stack) << stack.error().message;
    return stack ? std::move(stack.value()) : nullptr;
  }

  AmpPair() {
    EXPECT_GE(sodium_init(), 0);
    customer = node(*this, adp::IpEndpoint::V4(10, 0, 0, 1, 1000));
    bank = node(*this, adp::IpEndpoint::V4(10, 0, 0, 2, 2000));
    bank->Runtime().SetAcceptInbound(true);
    customer->Runtime().Start();
    bank->Runtime().Start();
    auto at = amp::FormatAdpMultiaddr(adp::IpEndpoint::V4(10, 0, 0, 2, 2000), bank->LocalPeerId());
    EXPECT_TRUE(at);
    EXPECT_TRUE(customer->Runtime().RegisterEndpoint("bank", *at));
  }

  void turn() {
    (void)customer->Runtime().Drive();
    (void)bank->Runtime().Drive();
    clock->Advance(5);
  }

  /** One call's channel: the message sent, the frames until the bank closes it (or about a wall-clock minute). */
  std::vector<std::string> call(const std::string& message) {
    auto policy = amp::ControlJsonChannelPolicy(std::chrono::milliseconds{0});
    policy.read_once = false;
    policy.max_message_bytes = 1024 * 1024;
    auto frames = std::make_shared<std::vector<std::string>>();
    auto closed = std::make_shared<bool>(false);
    amp::PortHandlers handlers;
    handlers.on_frame = [frames](Roe<std::vector<uint8_t>> frame) {
      if (frame) {
        frames->emplace_back(frame->begin(), frame->end());
      }
      return true;
    };
    handlers.on_closed = [closed](const amp::ChannelEnd&) { *closed = true; };
    std::optional<amp::PortOpenRoe> opened;
    const auto port = customer->Runtime().Guest().Port(std::string(AMP_PROTOCOL), policy);
    port->Open("bank", std::chrono::seconds(5), std::move(handlers),
               [&opened](amp::PortOpenRoe r) { opened = std::move(r); });
    for (int i = 0; i < 400 && !opened; ++i) {
      turn();
    }
    EXPECT_TRUE(opened && *opened) << (opened ? opened->error().message : "no answer to the open");
    if (!opened || !*opened) {
      return {};
    }
    customer->Runtime().PostToIo(
        [s = (*opened)->session, b = std::vector<uint8_t>(message.begin(), message.end())]() mutable {
          (void)s->Send(std::move(b));
        });
    // The call runs on the binding's own thread: drive until the bank answers and closes.
    for (int i = 0; i < 6000 && !*closed; ++i) {
      turn();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_TRUE(*closed) << "the bank closes the channel after its answer";
    return *frames;
  }
};

} // namespace

TEST_F(HostTest, ACustomerRoundTripOverAmp) {
  AmpPair amp;
  ASSERT_TRUE(amp.customer && amp.bank);
  ASSERT_NO_FATAL_FAILURE(openBank(amp.bank->LocalPeerId()));
  auto binding = AmpBinding::serve(*teller, amp.bank->Runtime().Guest());
  ASSERT_TRUE(binding) << binding.error().message;

  const auto one = [&](const std::string& call, const std::string& request) {
    const auto frames = amp.call(envelope(call, request));
    EXPECT_EQ(frames.size(), 1u) << "one answer per channel";
    return frames.empty() ? common::Object() : json(frames.front());
  };
  EXPECT_EQ(one("describe", "{}").getString("audience"), amp.bank->LocalPeerId());
  ASSERT_FALSE(one("open", signedBy(alice, OpenFields{typed(alice), filled('\x31'), ""})).contains("error"));
  ASSERT_FALSE(one("open", signedBy(bob, OpenFields{typed(bob), filled('\x32'), ""})).contains("error"));
  ASSERT_NO_FATAL_FAILURE(deposit(alice, 1000));

  const auto frames = amp.call(envelope("transfer", signedBy(alice, transfer(100))));
  ASSERT_EQ(frames.size(), 1u);
  expectReceipt(frames.front());
  EXPECT_EQ(one("balance", signedBy(bob, BalanceFields{})).getString("available"), "100");
  EXPECT_EQ(one("settle", "{}").getString("error"), "unsupported");
}

TEST_F(HostTest, TheAmpBindingServesOnlyUnderTheBanksAudience) {
  AmpPair amp;
  ASSERT_TRUE(amp.bank);
  ASSERT_NO_FATAL_FAILURE(openBank("12D3KooWOther"));
  EXPECT_FALSE(AmpBinding::serve(*teller, amp.bank->Runtime().Guest()));
}

TEST_F(HostTest, ATickerTicksUntilStopped) {
  ASSERT_NO_FATAL_FAILURE(openBank("12D3KooWBank"));
  {
    Ticker ticker(*teller, std::chrono::milliseconds(1));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  EXPECT_EQ(teller->call("describe", "{}").status, 200) << "the teller is free after the ticker stopped";
}
