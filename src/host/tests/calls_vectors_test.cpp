// The calls' vector cases (pp-specs contracts/bank CALLS § Vector cases), bank_vectors.json's `calls` and
// `call_refused`, read at the pinned pp-specs tag: every request a customer's round trip sent through the HTTP binding,
// and the refusals in CALLS' order. PP_WRITE_BANK_CALLS=<path> writes those two sections; new cases go to pp-specs
// first, added to the file, and the pin moves. The test checks the file against the
// cases it makes (signatures and authorizations are hedged, so those are as written), then checks the file alone:
// each signed case's bytes and signature by the codec, and each refusal over HTTP.

#include "TestBank.h"

#include "bank/contract/Account.h"
#include "bank/contract/Calls.h"
#include "bank/contract/Encoding.h"
#include "bank/contract/Journal.h"
#include "bank/host/HttpBinding.h"
#include "bank/host/Teller.h"

#include "amp/link/PeerId.h"
#include "common/ExtArea.h"
#include "common/ValueJson.h"

#include <client.h>
#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

using namespace pp;
using namespace pp::bank::engine;
using namespace pp::bank::engine::test_bank;
using namespace pp::bank::host;
using namespace pp::bank::contract;

namespace {

constexpr uint64_t VECTOR_SERIES = 4242;
constexpr int64_t T0 = 20'000;
/** In period 2, after the hold's expiry (slot 150, period 1). */
constexpr int64_t T1 = 2 * PERIOD_MS + 10;
const std::set<std::string> HEDGED = {"signature", "authorization", "release", "signed_bytes_hex"};

std::string hex(std::string_view bytes) {
  static constexpr char digits[] = "0123456789abcdef";
  std::string out;
  for (unsigned char c : bytes) {
    out += digits[c >> 4];
    out += digits[c & 0x0f];
  }
  return out;
}

Person fromIdentity(const std::string& identitySeed) {
  const auto seed = accountKeySeed(identitySeed, VECTOR_SERIES);
  auto pair = crypto::MlDsa::GenerateKeyPairFromSeed(crypto::ByteVector(seed.begin(), seed.end()));
  EXPECT_TRUE(pair);
  std::string pub(pair->public_key.begin(), pair->public_key.end());
  return {pub, std::string(pair->secret_key.begin(), pair->secret_key.end()), AccountId::ofKey(pub)};
}

std::string bankAudience() {
  auto pair = crypto::MlDsa::GenerateKeyPairFromSeed(crypto::ByteVector(32, 0x13));
  EXPECT_TRUE(pair);
  return amp::PeerIdFromIdentityKey(pair->public_key);
}

/** A bank on the vectors' series behind an HTTP binding, its clock set by the caller. */
class VectorBank {
public:
  explicit VectorBank(const std::string& name)
      : path_(std::filesystem::temp_directory_path() / ("pp_bank_vectors_" + name + ".sqlite")) {
    removeFiles();
    auto journal = Journal::open(path_.string());
    EXPECT_TRUE(journal);
    BankConfig config;
    config.audience = bankAudience();
    config.receiptPublicKey = receiptKey_.publicKey;
    config.receiptSecretKey = receiptKey_.secretKey;
    config.network = "testnet";
    auto opened = Bank::open(config, makeBook(VECTOR_SERIES), std::move(journal.value()));
    EXPECT_TRUE(opened);
    teller_ = std::make_unique<Teller>(std::move(opened.value()), [this] { return now; });
    binding_ = std::make_unique<HttpBinding>(*teller_, HttpOptions{});
    auto port = binding_->start();
    EXPECT_TRUE(port);
    client_ = std::make_unique<httplib::Client>("127.0.0.1", port.valueOr(0));
  }
  ~VectorBank() {
    client_.reset();
    binding_.reset();
    teller_.reset();
    removeFiles();
  }

  std::pair<int, std::string> post(const std::string& call, const std::string& body) {
    auto res = client_->Post("/" + call, body, "application/json");
    EXPECT_TRUE(res);
    return res ? std::make_pair(res->status, res->body) : std::make_pair(0, std::string());
  }
  Teller& teller() { return *teller_; }

  int64_t now = T0;

private:
  void removeFiles() {
    for (const char* suffix : {"", "-wal", "-shm"}) {
      std::filesystem::remove(path_.string() + suffix);
    }
  }

  std::filesystem::path path_;
  Person receiptKey_ = person('\x55');
  std::unique_ptr<Teller> teller_;
  std::unique_ptr<HttpBinding> binding_;
  std::unique_ptr<httplib::Client> client_;
};

common::Value array(std::vector<common::Value> values) {
  return common::ArrayValue(std::move(values));
}

common::Object parsed(const std::string& json) {
  auto object = common::ParseObject(json);
  EXPECT_TRUE(object) << json;
  return object ? object.value() : common::Object();
}

/** Makes the cases: a customer's round trip of every phase-2 call, then the refusals. */
class CallVectors {
public:
  /** The two sections bank_vectors.json gains: `calls` and `call_refused`. */
  common::Object make() {
    common::Object calls;
    calls.set("description",
              "The calls' requests (contracts/bank CALLS), each sent in this order through a bank's HTTP binding and "
              "answered 200: open, balance, statement, transfer, refund, hold, capture, release and move so far. "
              "Signers are account_keys' keys (identity seeds 0x11 and 0x12, series 4242). Signatures and "
              "authorizations are hedged, so they are as written: a reader checks signed_bytes_hex from the request "
              "and the signature over it. A field the bank doesn't know (`note`) is read and dropped.");
    calls.set("generator", "pp-bank (src/host/tests/calls_vectors_test.cpp; PP_WRITE_BANK_CALLS)");
    calls.set("audience", bank_.teller().audience());
    calls.set("series", std::to_string(VECTOR_SERIES));
    common::Object signers;
    signers.set("payer", hex(payerSeed_));
    signers.set("payee", hex(payeeSeed_));
    calls.set("signer_identity_seeds_hex", common::ObjectValue(std::move(signers)));
    scenario();
    calls.set("cases", array(std::move(calls_)));

    common::Object refused;
    refused.set("description",
                "Requests a bank refuses, in CALLS' check order: each sent at `now_ms` to a bank with `calls`' "
                "audience where `calls`' two `open`s were answered, answering `{ \"error\": error }` with `status`. "
                "The bank's newest sign version is 1 (the sign_version cases are true of such a bank). The ext entries "
                "use id 0x7fff, non-critical in `calls` and critical (0xffff) here: the last id SIGNED_EXTENSIONS' "
                "next-free rule would assign. A call name that will never be a call is `no_such_call`.");
    refused.set("generator", "pp-bank (src/host/tests/calls_vectors_test.cpp; PP_WRITE_BANK_CALLS)");
    refusals();
    refused.set("cases", array(std::move(refused_)));

    common::Object root;
    root.set("calls", common::ObjectValue(std::move(calls)));
    root.set("call_refused", common::ObjectValue(std::move(refused)));
    return root;
  }

private:
  SignedCall signedBy(const Person& who, CallFields fields) {
    SignedCall c{bank_.teller().audience(), who.id, std::move(fields), bank_.now};
    EXPECT_TRUE(c.sign(who.secretKey));
    return c;
  }

  /** Sends a signed call, expects 200 and records it as a case; the `seq` of the entry it answers, if any. */
  uint64_t send(const std::string& name, const char* signer, const SignedCall& c, common::Object request = {}) {
    if (request.empty()) {
      request = parsed(c.toJson());
    }
    const auto call = std::string(nameOf(c.call()));
    const auto [status, body] = bank_.post(call, common::DumpJson(request));
    EXPECT_EQ(status, 200) << name << ": " << body;
    common::Object o;
    o.set("name", name);
    o.set("call", call);
    o.set("signer", signer);
    o.set("request", common::ObjectValue(std::move(request)));
    o.set("signed_bytes_hex", hex(c.signedBytes()));
    calls_.push_back(common::ObjectValue(std::move(o)));
    const auto entry = parsed(body).getString("entry");
    if (!entry) {
      return 0;
    }
    const auto decoded = Entry::decode(fromBase64Url(*entry).value_or(""));
    return decoded ? decoded->seq : 0;
  }

  /** Sends a request the bank refuses at `now_ms` and records it with the refusal. */
  void refuse(const std::string& name, const std::string& call, const common::Object& request, int64_t nowMs,
              Refusal expected) {
    const auto saved = bank_.now;
    bank_.now = nowMs;
    const auto [status, body] = bank_.post(call, common::DumpJson(request));
    bank_.now = saved;
    EXPECT_EQ(status, statusOf(expected)) << name;
    EXPECT_EQ(parsed(body).getString("error"), std::string(codeOf(expected))) << name;
    common::Object o;
    o.set("name", name);
    o.set("call", call);
    o.set("request", common::ObjectValue(request));
    o.set("now_ms", std::to_string(nowMs));
    o.set("error", std::string(codeOf(expected)));
    o.set("status", static_cast<uint64_t>(statusOf(expected)));
    refused_.push_back(common::ObjectValue(std::move(o)));
  }

  OwnedLeaf leafOf(const Person& who) {
    auto leaf = bank_.teller().withBank([&](Bank& bank, int64_t) { return bank.book().account(who.id)->leaf; });
    leaf.bringTo(static_cast<uint64_t>(bank_.now / PERIOD_MS));
    return leaf;
  }
  OwnedLeaf holdLeaf(uint64_t seq) {
    auto leaf = bank_.teller().withBank([&](Bank& bank, int64_t) { return bank.book().hold(seq)->leaf; });
    leaf.bringTo(static_cast<uint64_t>(bank_.now / PERIOD_MS));
    return leaf;
  }
  std::string authorize(const Person& who, const OwnedLeaf& leaf, uint64_t decrease, std::string purpose) {
    return test_bank::authorize(who, leaf, decrease, std::move(purpose), VECTOR_SERIES);
  }

  static std::string typed(const Person& who) { return std::string(1, '\x01') + who.publicKey; }

  void scenario() {
    send("open_payer", "payer",
         signedBy(payer_, OpenFields{typed(payer_), accountState(payerSeed_, VECTOR_SERIES, 0), ""}));
    send("open_payee", "payee",
         signedBy(payee_, OpenFields{typed(payee_), accountState(payeeSeed_, VECTOR_SERIES, 0), ""}));
    ASSERT_TRUE(
        bank_.teller().withBank([&](Bank& bank, int64_t now) { return bank.deposit(payer_.id, 1, 1000, now); }));

    const auto paid =
        send("transfer", "payer",
             signedBy(payer_,
                      TransferFields{"t-1", payee_.id, 100, filled('\x61'),
                                     authorize(payer_, leafOf(payer_), 102,
                                               owned::creditPurposeToClaim(payee_.id.bytes(), 100, filled('\x61')))}));
    {
      // One non-critical entry in the ext area: signed over, and not one the bank must know.
      auto c = SignedCall{bank_.teller().audience(), payer_.id,
                          TransferFields{"t-2", payee_.id, 10, filled('\x62'),
                                         authorize(payer_, leafOf(payer_), 12,
                                                   owned::creditPurposeToClaim(payee_.id.bytes(), 10, filled('\x62')))},
                          bank_.now};
      auto ext = ExtArea::FromEntries({{0x7fff, {9}}});
      ASSERT_TRUE(ext);
      c.ext = ext.value();
      ASSERT_TRUE(c.sign(payer_.secretKey));
      send("transfer_with_a_noncritical_ext", "payer", c);
    }
    send("refund", "payee",
         signedBy(payee_, RefundFields{"rf-1", paid, 60, filled('\x71'),
                                       authorize(payee_, leafOf(payee_), 61,
                                                 owned::creditPurposeToClaim(payer_.id.bytes(), 60, filled('\x71')))}));
    send("balance", "payer", signedBy(payer_, BalanceFields{}));
    {
      // A field the bank doesn't know is ignored (CALLS: later fields are added, never required).
      const auto c = signedBy(payer_, BalanceFields{});
      auto request = parsed(c.toJson());
      request.set("note", "later");
      send("balance_with_an_unknown_field", "payer", c, std::move(request));
    }
    send("statement", "payee", signedBy(payee_, StatementFields{0, 10}));

    // A hold of 50 for the payee until slot 150, with the release signed ahead for period 2.
    const uint64_t expiry = 150;
    const auto stateOfHold = holdState(payerSeed_, VECTOR_SERIES, "h-1");
    owned::Ids ids;
    ids.kind = program::Leaf::KIND_HOLD;
    ids.accountId = payee_.id.bytes();
    ids.payerId = payer_.id.bytes();
    ids.expirySlot = expiry;
    OwnedLeaf ahead(ids, stateOfHold, 0);
    ahead.bringTo(2);
    const auto held = send(
        "hold", "payer",
        signedBy(
            payer_,
            HoldFields{
                "h-1", payee_.id, expiry, 50, filled('\x42'), stateOfHold, "order 17",
                authorize(payer_, leafOf(payer_), 51,
                          owned::creditPurposeToHold(payer_.id.bytes(), payee_.id.bytes(), expiry, 50, filled('\x42'))),
                filled('\x43'),
                authorize(payer_, ahead, 50, owned::creditPurposeToClaim(payer_.id.bytes(), 49, filled('\x43')))}));
    send(
        "capture", "payee",
        signedBy(payee_, CaptureFields{"c-1", held, 20, filled('\x45'),
                                       authorize(payee_, holdLeaf(held), 21,
                                                 owned::creditPurposeToClaim(payee_.id.bytes(), 20, filled('\x45')))}));

    bank_.now = T1;
    send(
        "release", "payer",
        signedBy(payer_, ReleaseFields{"r-1", held, 28, filled('\x47'),
                                       authorize(payer_, holdLeaf(held), 29,
                                                 owned::creditPurposeToClaim(payer_.id.bytes(), 28, filled('\x47')))}));
    const auto leaf = leafOf(payer_);
    send("move", "payer",
         signedBy(
             payer_,
             MoveFields{"mv-1", accountState(payerSeed_, VECTOR_SERIES, 1), leaf.amount() - 1, filled('\x73'),
                        authorize(payer_, leaf, leaf.amount(),
                                  owned::creditPurposeToClaim(payer_.id.bytes(), leaf.amount() - 1, filled('\x73')))}));
    bank_.now = T0;
  }

  void refusals() {
    const auto good = [&] { return parsed(signedBy(payer_, StatementFields{0, 10}).toJson()); };
    {
      auto r = good();
      r.erase("sign_version");
      refuse("sign_version_missing", "statement", r, T0, Refusal::ClientUpgradeRequired);
    }
    {
      auto r = good();
      r.set("sign_version", uint64_t{2});
      refuse("sign_version_newer", "statement", r, T0, Refusal::BankUpgradeRequired);
    }
    {
      SignedCall c{"QmAnotherBank", payer_.id, StatementFields{0, 10}, T0};
      ASSERT_TRUE(c.sign(payer_.secretKey));
      refuse("wrong_audience", "statement", parsed(c.toJson()), T0, Refusal::WrongAudience);
    }
    {
      auto r = good();
      r.set("audience", "QmAnotherBank");
      r.set("limit", uint64_t{0});
      refuse("malformed_and_wrong_audience", "statement", r, T0, Refusal::WrongAudience);
    }
    {
      auto r = good();
      r.set("limit", uint64_t{0});
      refuse("malformed_and_bad_signature", "statement", r, T0, Refusal::InvalidRequest);
    }
    refuse("stale_timestamp", "statement", good(), T0 + TIME_WINDOW_MS + 1, Refusal::StaleTimestamp);
    {
      const auto stranger = fromIdentity(filled('\x14'));
      refuse("unknown_account", "balance", parsed(signedBy(stranger, BalanceFields{}).toJson()), T0,
             Refusal::UnknownAccount);
    }
    {
      auto r = good();
      r.set("signature", parsed(signedBy(payee_, StatementFields{0, 10}).toJson()).getString("signature").value());
      refuse("another_keys_signature", "statement", r, T0, Refusal::BadSignature);
    }
    {
      // An open signed by the payee for the payer's key: the account isn't its key's.
      SignedCall c{bank_.teller().audience(), payee_.id,
                   OpenFields{typed(payer_), accountState(payerSeed_, VECTOR_SERIES, 0), ""}, T0};
      ASSERT_TRUE(c.sign(payee_.secretKey));
      refuse("open_account_not_its_key", "open", parsed(c.toJson()), T0, Refusal::BadSignature);
    }
    {
      auto c = signedBy(payer_, StatementFields{0, 10});
      auto ext = ExtArea::FromEntries({{0xffff, {1, 2}}});
      ASSERT_TRUE(ext);
      c.ext = ext.value();
      ASSERT_TRUE(c.sign(payer_.secretKey));
      refuse("unknown_critical_ext", "statement", parsed(c.toJson()), T0, Refusal::BankUpgradeRequired);
    }
    refuse("unknown_call", "no_such_call", common::Object(), T0, Refusal::Unsupported);
  }

  std::string payerSeed_ = filled('\x11');
  std::string payeeSeed_ = filled('\x12');
  Person payer_ = fromIdentity(payerSeed_);
  Person payee_ = fromIdentity(payeeSeed_);
  VectorBank bank_{"make"};
  std::vector<common::Value> calls_;
  std::vector<common::Value> refused_;
};

std::optional<int64_t> numberOf(const common::Value& v) {
  if (const auto* i = std::get_if<int64_t>(&v)) {
    return *i;
  }
  if (const auto* u = std::get_if<uint64_t>(&v); u && *u <= static_cast<uint64_t>(INT64_MAX)) {
    return static_cast<int64_t>(*u);
  }
  return std::nullopt;
}

// As vectors_test's: every field made is in the file with the same value, hedged ones aside, and nothing else.
void expectSame(const common::Value& made, const common::Value& published, const std::string& where) {
  if (const auto* a = common::asObject(made)) {
    const auto* b = common::asObject(published);
    ASSERT_TRUE(b) << where << ": not an object";
    EXPECT_EQ(a->size(), b->size()) << where << ": another set of fields";
    for (const auto& [key, value] : a->fields()) {
      if (HEDGED.contains(key)) {
        EXPECT_TRUE(b->contains(key)) << where << "." << key;
        continue;
      }
      auto slot = b->fields().tryGet(key);
      ASSERT_TRUE(slot) << where << "." << key << ": missing";
      expectSame(value, slot->get(), where + "." + key);
    }
    return;
  }
  if (const auto* a = common::asArray(made)) {
    const auto* b = common::asArray(published);
    ASSERT_TRUE(b) << where << ": not an array";
    ASSERT_EQ(a->elements.size(), b->elements.size()) << where;
    for (size_t i = 0; i < a->elements.size(); ++i) {
      expectSame(a->elements[i], b->elements[i], where + "[" + std::to_string(i) + "]");
    }
    return;
  }
  if (auto n = numberOf(made)) {
    EXPECT_EQ(n, numberOf(published)) << where;
    return;
  }
  EXPECT_TRUE(common::valueEqual(made, published)) << where;
}

common::Object readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  EXPECT_TRUE(in.good()) << path;
  std::stringstream text;
  text << in.rdbuf();
  return parsed(text.str());
}

} // namespace

TEST(CallVectors, MatchTheFile) {
  const auto made = CallVectors().make();
  if (const char* path = std::getenv("PP_WRITE_BANK_CALLS"); path && *path) {
    std::ofstream out(path, std::ios::binary);
    out << common::DumpJson(made, 2) << "\n";
    ASSERT_TRUE(out.good());
  }
  const auto file = readFile(PP_BANK_CALLS_PATH);
  for (const char* section : {"calls", "call_refused"}) {
    const auto* published = file.getObject(section);
    ASSERT_TRUE(published) << section;
    expectSame(common::ObjectValue(*made.getObject(section)), common::ObjectValue(*published), section);
  }
}

// The file alone: each signed case reads back to its request, its signed bytes are the file's and its signature is
// its signer's.
TEST(CallVectors, TheSignedCasesCheck) {
  const auto file = readFile(PP_BANK_CALLS_PATH);
  const auto* section = file.getObject("calls");
  ASSERT_TRUE(section);
  const auto* seeds = section->getObject("signer_identity_seeds_hex");
  ASSERT_TRUE(seeds);
  const auto* calls = section->getArray("cases");
  ASSERT_TRUE(calls);
  for (const auto& element : calls->elements) {
    const auto* c = common::asObject(element);
    ASSERT_TRUE(c);
    const auto name = c->getString("name").value_or("");
    const auto name_ = callNamed(c->getString("call").value_or(""));
    ASSERT_TRUE(name_) << name;
    auto request = *c->getObject("request");
    auto read = SignedCall::fromJson(*name_, common::DumpJson(request));
    ASSERT_TRUE(read) << name;
    EXPECT_EQ(hex(read->signedBytes()), c->getString("signed_bytes_hex")) << name;
    const auto seedHex = seeds->getString(c->getString("signer").value_or("")).value_or("");
    std::string seed;
    for (size_t i = 0; i + 1 < seedHex.size(); i += 2) {
      seed += static_cast<char>(std::stoi(seedHex.substr(i, 2), nullptr, 16));
    }
    EXPECT_TRUE(read->verifies(fromIdentity(seed).publicKey)) << name;
    request.erase("note"); // the unknown field: read, then dropped
    expectSame(common::ObjectValue(parsed(read->toJson())), common::ObjectValue(request), name);
  }
}

// The file alone: each refusal over HTTP, at its `now_ms`, from a bank where the two `open`s were answered.
TEST(CallVectors, TheRefusalsCheckOverHttp) {
  const auto file = readFile(PP_BANK_CALLS_PATH);
  VectorBank bank("check");
  const auto* calls = file.getObject("calls");
  const auto* refused = file.getObject("call_refused");
  ASSERT_TRUE(calls && refused);
  ASSERT_EQ(calls->getString("audience"), bank.teller().audience());
  for (const auto& element : calls->getArray("cases")->elements) {
    const auto* c = common::asObject(element);
    if (c->getString("call") == "open") {
      ASSERT_EQ(bank.post("open", common::DumpJson(*c->getObject("request"))).first, 200);
    }
  }
  for (const auto& element : refused->getArray("cases")->elements) {
    const auto* c = common::asObject(element);
    const auto name = c->getString("name").value_or("");
    bank.now = std::stoll(c->getString("now_ms").value_or("0"));
    const auto [status, body] =
        bank.post(c->getString("call").value_or(""), common::DumpJson(*c->getObject("request")));
    EXPECT_EQ(status, numberOf(c->fields().tryGet("status")->get())) << name;
    EXPECT_EQ(parsed(body).getString("error"), c->getString("error")) << name;
  }
}
