// The bank's frozen vectors (pp-specs vectors/bank_vectors.json, contracts/bank). Every case in one of pp-ledger's
// shared formats is made by pp-ledger's code. PP_WRITE_BANK_VECTORS=<path> writes a fresh file; without it, the cases
// are made and checked here.
#include "bank/contract/Account.h"
#include "bank/contract/Encoding.h"
#include "bank/contract/Journal.h"
#include "bank/contract/Leaves.h"
#include "bank/contract/PaymentNote.h"
#include "bank/contract/Receipt.h"

#include "common/ValueJson.h"
#include "crypto/MlDsa.h"
#include "ledger/program/Bytes.h"
#include "ledger/program/Owner.h"
#include "ledger/program/Tree.h"
// Until pp-ledger moves them into the shared-format units: depositReference, payoutPurpose.
#include "ledger/program/Vault.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>

using namespace pp::bank::contract;
namespace program = pp::ledger::program;
namespace common = pp::common;

namespace {

std::string hex(std::string_view bytes) {
  return program::hexOf(bytes);
}

std::string filled(char byte, size_t size = 32) {
  return std::string(size, byte);
}

struct Key {
  std::string seed;
  std::string publicKey;
  std::string secretKey;
};

Key keyFrom(const std::string& seed) {
  auto pair = pp::crypto::MlDsa::GenerateKeyPairFromSeed(pp::crypto::ByteVector(seed.begin(), seed.end()));
  EXPECT_TRUE(pair);
  return {seed, std::string(pair->public_key.begin(), pair->public_key.end()),
          std::string(pair->secret_key.begin(), pair->secret_key.end())};
}

common::Value array(std::vector<common::Value> values) {
  return common::ArrayValue(std::move(values));
}

common::Value object(common::Object value) {
  return common::ObjectValue(std::move(value));
}

common::Object legJson(const Leg& leg) {
  common::Object o;
  o.set("leaf_key_hex", hex(leg.leafKey));
  o.set("delta", std::to_string(leg.delta));
  o.set("amount_after", decimal(leg.amountAfter));
  o.set("debited_after", decimal(leg.debitedAfter));
  o.set("last_auth_hex", hex(leg.lastAuth));
  o.set("bytes_hex", hex(leg.encode()));
  o.set("leg_hash_hex", hex(leg.hash()));
  return o;
}

common::Object entryJson(const Entry& entry, const std::vector<Leg>& legs) {
  common::Object o;
  o.set("seq", decimal(entry.seq));
  o.set("prev_hash_hex", hex(entry.prevHash));
  o.set("kind", static_cast<uint64_t>(entry.kind));
  std::vector<common::Value> legValues;
  for (const auto& leg : legs) {
    legValues.push_back(object(legJson(leg)));
  }
  o.set("legs", array(std::move(legValues)));
  o.set("key", entry.key);
  o.set("reference", entry.reference);
  o.set("time_ms", std::to_string(entry.timeMs));
  o.set("body_hex", hex(entry.body()));
  o.set("entry_hash_hex", hex(entry.hash()));
  return o;
}

// The verdict a reader reaches on a `refused` case's input.
bool isRefused(const std::string& format, const std::string& input) {
  if (format == "account_id") {
    return !AccountId::parse(input);
  }
  if (format == "payment_note") {
    return !PaymentNote::fromJson(input);
  }
  auto bytes = std::string();
  for (size_t i = 0; i + 1 < input.size(); i += 2) {
    bytes += static_cast<char>(std::stoi(input.substr(i, 2), nullptr, 16));
  }
  if (format == "entry_body_hex") {
    return !Entry::decode(bytes);
  }
  if (format == "leg_hex") {
    return !Leg::decode(bytes);
  }
  return false;
}

Entry entryOver(uint64_t seq, std::string prevHash, EntryKind kind, const std::vector<Leg>& legs, std::string key,
                std::string reference) {
  Entry entry;
  entry.seq = seq;
  entry.prevHash = std::move(prevHash);
  entry.kind = kind;
  for (const auto& leg : legs) {
    entry.legHashes.push_back(leg.hash());
  }
  entry.key = std::move(key);
  entry.reference = std::move(reference);
  entry.timeMs = 1796169600000;
  return entry;
}

common::Object makeVectors() {
  common::Object root;
  root.set("description",
           "The bank's formats (pp-specs contracts/bank): an account's key seed, Account ID and chain states, journal "
           "legs and "
           "entries, receipts as pp-ledger leaf statements, leaf keys, the salt chain, owned leaves with credit lists, "
           "a period's tree with a proof, payment notes, a deposit reference and the purposes the calls carry; and "
           "inputs a reader refuses. ML-DSA-65 keys from 32 bytes of the seed byte; signatures are hedged, so signed "
           "statements are as written. u64 and i64 values are decimal strings; bytes are hex unless named _b64.");
  root.set("format", uint64_t{1});
  root.set("generator", "pp-bank (src/contract/tests/vectors_test.cpp; PP_WRITE_BANK_VECTORS)");
  root.set("statement_domain", std::string(STATEMENT_DOMAIN));

  // An account's key for a bank, from an identity seed and the bank's series.
  const std::string identitySeed = filled('\x11');
  const uint64_t series = 4242;
  const auto payerKey = keyFrom(accountKeySeed(identitySeed, series));
  const auto payeeKey = keyFrom(accountKeySeed(filled('\x12'), series));
  const auto payer = AccountId::ofKey(payerKey.publicKey);
  const auto payee = AccountId::ofKey(payeeKey.publicKey);
  {
    std::vector<common::Value> cases;
    for (const auto& [seed, key] : {std::pair{identitySeed, payerKey}, std::pair{filled('\x12'), payeeKey}}) {
      common::Object o;
      o.set("identity_seed_hex", hex(seed));
      o.set("series", decimal(series));
      o.set("key_seed_hex", hex(key.seed));
      o.set("account_id", AccountId::ofKey(key.publicKey).text());
      o.set("state_0_hex", hex(accountState(seed, series, 0)));
      o.set("state_1_hex", hex(accountState(seed, series, 1)));
      cases.push_back(object(std::move(o)));
    }
    root.set("account_keys", array(std::move(cases)));
  }

  // Leaf keys in one period, from salts of the chain of states.
  const std::string payerState = accountState(identitySeed, series, 0);
  const std::string payeeState = accountState(filled('\x12'), series, 0);
  const std::string holdKeyText = "hold-2026-12-22-1";
  const std::string holdStateValue = holdState(identitySeed, series, holdKeyText);
  const uint64_t expirySlot = 900000;
  const auto payerLeaf = accountLeafKey(program::owned::saltOf(payerState), payer);
  const auto payeeLeaf = accountLeafKey(program::owned::saltOf(payeeState), payee);
  const auto holdLeaf = holdLeafKey(program::owned::saltOf(holdStateValue), payer, payee, expirySlot);
  const auto bankLeaf = accountLeafKey(program::owned::saltOf(filled('\x24')), AccountId::ofKey(filled('\x30', 1952)));
  {
    common::Object keys;
    common::Object account;
    account.set("state_hex", hex(payerState));
    account.set("salt_hex", hex(program::owned::saltOf(payerState)));
    account.set("account_id", payer.text());
    account.set("key_hex", hex(payerLeaf));
    keys.set("account", object(std::move(account)));
    common::Object hold;
    hold.set("identity_seed_hex", hex(identitySeed));
    hold.set("series", decimal(series));
    hold.set("hold_key", holdKeyText);
    hold.set("state_hex", hex(holdStateValue));
    hold.set("salt_hex", hex(program::owned::saltOf(holdStateValue)));
    hold.set("payer", payer.text());
    hold.set("payee", payee.text());
    hold.set("expiry_slot", decimal(expirySlot));
    hold.set("key_hex", hex(holdLeaf));
    keys.set("hold", object(std::move(hold)));
    common::Object wallet;
    const auto walletSeed = filled('\x25');
    wallet.set("seed_hex", hex(walletSeed));
    wallet.set("period", decimal(7));
    wallet.set("salt_hex", hex(walletSalt(walletSeed, 7)));
    wallet.set("wallet_id", "wallet:acme-ops-1");
    wallet.set("key_hex", hex(walletLeafKey(walletSalt(walletSeed, 7), "wallet:acme-ops-1")));
    keys.set("wallet", object(std::move(wallet)));
    root.set("leaf_keys", object(std::move(keys)));

    common::Object chain;
    chain.set("state_0_hex", hex(payerState));
    std::vector<common::Value> states, salts;
    std::string state = payerState;
    for (int p = 0; p < 3; ++p) {
      states.push_back(common::Value(hex(state)));
      salts.push_back(common::Value(hex(program::owned::saltOf(state))));
      state = program::owned::nextState(state);
    }
    chain.set("states_hex", array(std::move(states)));
    chain.set("salts_hex", array(std::move(salts)));
    root.set("salt_chain", object(std::move(chain)));
  }

  // The purposes the calls carry, and a payer's authorization for a transfer with a fee.
  const std::string nonce = filled('\x31');
  const uint64_t credited = 300;
  const uint64_t fee = 2;
  const auto toClaim = program::owned::creditPurposeToClaim(payee.bytes(), credited, nonce);
  const auto toHold = program::owned::creditPurposeToHold(payer.bytes(), payee.bytes(), expirySlot, 500, nonce);
  const uint64_t vault = 4243;
  const auto payout = program::vault::payoutPurpose(vault, 1000, 77);
  {
    common::Object purposes;
    common::Object claim;
    claim.set("payee", payee.text());
    claim.set("credited", decimal(credited));
    claim.set("nonce_hex", hex(nonce));
    claim.set("purpose_hex", hex(toClaim));
    purposes.set("credit_to_claim", object(std::move(claim)));
    common::Object hold;
    hold.set("payer", payer.text());
    hold.set("payee", payee.text());
    hold.set("expiry_slot", decimal(expirySlot));
    hold.set("credited", decimal(500));
    hold.set("nonce_hex", hex(nonce));
    hold.set("purpose_hex", hex(toHold));
    purposes.set("credit_to_hold", object(std::move(hold)));
    common::Object out;
    out.set("vault", decimal(vault));
    out.set("amount", decimal(1000));
    out.set("destination", decimal(77));
    out.set("purpose_hex", hex(payout));
    purposes.set("payout", object(std::move(out)));
    root.set("purposes", object(std::move(purposes)));
  }

  program::Authorization auth;
  auth.series = series;
  auth.domain = std::string(STATEMENT_DOMAIN);
  auth.key = payerLeaf;
  auth.prevDebited = 200;
  auth.decrease = credited + fee;
  auth.purpose = toClaim;
  EXPECT_TRUE(auth.sign(payerKey.secretKey));
  const auto authId = auth.id();
  {
    common::Object a;
    a.set("signer", payer.text());
    a.set("signed_bytes_hex", hex(auth.signedBytes()));
    a.set("encoded_hex", hex(auth.encode()));
    a.set("auth_id_hex", hex(authId));
    a.set("fee", decimal(fee));
    root.set("authorization", object(std::move(a)));
  }

  // A transfer: the payer's leaf, the payee's and the bank's fee, each with its leg and its receipt statement.
  const Leg payerLeg{payerLeaf, -static_cast<int64_t>(credited + fee), 698, auth.debitedAfter(), authId};
  const Leg payeeLeg{payeeLeaf, static_cast<int64_t>(credited), 300, 0, program::owned::zeros()};
  const Leg feeLeg{bankLeaf, static_cast<int64_t>(fee), 52, 0, program::owned::zeros()};
  const std::vector<Leg> transferLegs{payerLeg, payeeLeg, feeLeg};
  const auto transfer = entryOver(9, filled('\x41'), EntryKind::Transfer, transferLegs, "pay-2026-12-22-1", "");
  const Entry payoutPaid = entryOver(10, transfer.hash(), EntryKind::PayoutPaid, {}, "", "3");
  {
    root.set("entries", array({object(entryJson(transfer, transferLegs)), object(entryJson(payoutPaid, {}))}));

    const auto receiptKey = keyFrom(filled('\x51'));
    std::vector<common::Value> receipts;
    for (size_t i = 0; i < transferLegs.size(); ++i) {
      auto statement = legStatement(transfer, i, transferLegs[i]);
      EXPECT_TRUE(statement);
      EXPECT_TRUE(statement->sign(receiptKey.secretKey));
      common::Object o;
      o.set("entry_seq", decimal(transfer.seq));
      o.set("leg_index", static_cast<uint64_t>(i));
      o.set("sequence", decimal(statement->sequence));
      o.set("content_hash_hex", hex(statement->contentHash));
      o.set("signed_bytes_hex", hex(statement->signedBytes()));
      o.set("statement_hex", hex(statement->encode()));
      receipts.push_back(object(std::move(o)));
    }
    common::Object r;
    r.set("receipt_key_seed_hex", hex(receiptKey.seed));
    r.set("receipt_key_b64", base64Url(receiptKey.publicKey));
    r.set("legs", array(std::move(receipts)));
    root.set("receipts", object(std::move(r)));
  }

  // The payee's owned leaf at the period's end: its credit list holds the payment (by the authorization's id) and a
  // deposit (by its number in the vault).
  const auto depositId = program::owned::depositCreditId(vault, 12);
  auto credits = program::owned::creditList({{program::owned::authCreditId(authId), credited}, {depositId, 1000}});
  EXPECT_TRUE(credits);
  const uint64_t amount = 1300;
  const uint64_t creditedBefore = 0;
  const auto content = transfer.hash();
  const auto leafContent =
      program::owned::contentHash(0, program::owned::zeros(), creditedBefore, credits->root().hash, content);
  {
    common::Object o;
    o.set("key_hex", hex(payeeLeaf));
    std::vector<common::Value> list;
    for (const auto& entry : credits->leaves()) {
      common::Object c;
      c.set("id_hex", hex(entry.key));
      c.set("amount", decimal(entry.amount));
      list.push_back(object(std::move(c)));
    }
    o.set("credits", array(std::move(list)));
    o.set("credits_root_hex", hex(credits->root().hash));
    o.set("credits_total", decimal(credits->root().sum));
    o.set("amount", decimal(amount));
    o.set("debited", decimal(0));
    o.set("last_auth_hex", hex(program::owned::zeros()));
    o.set("credited_before", decimal(creditedBefore));
    o.set("content_hex", hex(content));
    o.set("content_hash_hex", hex(leafContent));
    root.set("owned_leaves", array({object(std::move(o))}));
  }

  // A period's tree: an empty period, and one of three leaves (padded to four) with each leaf's proof.
  {
    std::vector<common::Value> trees;
    auto empty = program::Tree::build({});
    EXPECT_TRUE(empty);
    common::Object e;
    e.set("leaves", array({}));
    e.set("root_hex", hex(empty->root().hash));
    e.set("total", decimal(empty->root().sum));
    e.set("depth", static_cast<uint64_t>(empty->depth()));
    trees.push_back(object(std::move(e)));

    std::vector<program::Leaf> leaves{
        {payeeLeaf, leafContent, amount},
        {payerLeaf,
         program::owned::contentHash(auth.debitedAfter(), authId, 1000, program::Tree::build({})->root().hash, content),
         698},
        {holdLeaf,
         program::owned::contentHash(0, program::owned::zeros(), 0, program::Tree::build({})->root().hash,
                                     program::owned::zeros()),
         0},
    };
    std::sort(leaves.begin(), leaves.end(), [](const auto& a, const auto& b) { return a.key < b.key; });
    auto tree = program::Tree::build(leaves);
    EXPECT_TRUE(tree);
    common::Object t;
    std::vector<common::Value> leafValues, proofs;
    for (size_t i = 0; i < tree->leaves().size(); ++i) {
      const auto& leaf = tree->leaves()[i];
      common::Object l;
      l.set("key_hex", hex(leaf.key));
      l.set("content_hash_hex", hex(leaf.contentHash));
      l.set("amount", decimal(leaf.amount));
      l.set("leaf_hash_hex", hex(leaf.hash()));
      leafValues.push_back(object(std::move(l)));
      common::Object p;
      p.set("index", decimal(i));
      p.set("path_hex", hex(tree->path(i).encode()));
      proofs.push_back(object(std::move(p)));
    }
    t.set("leaves", array(std::move(leafValues)));
    t.set("root_hex", hex(tree->root().hash));
    t.set("total", decimal(tree->root().sum));
    t.set("depth", static_cast<uint64_t>(tree->depth()));
    t.set("proofs", array(std::move(proofs)));
    trees.push_back(object(std::move(t)));
    root.set("trees", array(std::move(trees)));
  }

  // A payment note, a deposit reference.
  {
    const PaymentNote note{series, authId, credited, nonce, std::nullopt};
    common::Object n;
    n.set("json", note.toJson());
    n.set("credit_id_hex", hex(note.creditId()));
    const PaymentNote withPayer{series, authId, credited, nonce, payer};
    common::Object p;
    p.set("json", withPayer.toJson());
    p.set("credit_id_hex", hex(withPayer.creditId()));
    root.set("payment_notes", array({object(std::move(n)), object(std::move(p))}));

    const auto refNonce = filled('\x61');
    common::Object d;
    d.set("account_id", payer.text());
    d.set("ref_nonce_hex", hex(refNonce));
    d.set("reference_hex", hex(program::vault::depositReference(payer.bytes(), refNonce)));
    d.set("vault", decimal(vault));
    d.set("number", decimal(12));
    d.set("credit_id_hex", hex(depositId));
    root.set("deposits", array({object(std::move(d))}));
  }

  // What a reader refuses.
  {
    std::vector<common::Value> refused;
    auto add = [&](std::string what, std::string input, std::string why) {
      EXPECT_TRUE(isRefused(what, input)) << what << ": " << why;
      common::Object o;
      o.set("format", std::move(what));
      o.set("input", std::move(input));
      o.set("why", std::move(why));
      refused.push_back(object(std::move(o)));
    };
    auto badKind = transfer.body();
    badKind[8 + 32] = 14;
    add("entry_body_hex", hex(badKind), "unknown kind");
    auto payoutWithLeg = payoutPaid;
    payoutWithLeg.legHashes.push_back(payerLeg.hash());
    add("entry_body_hex", hex(payoutWithLeg.body()), "a payout entry has no legs");
    add("entry_body_hex", hex(transfer.body() + std::string(1, '\0')), "bytes after the body");
    add("leg_hex", hex(payerLeg.encode().substr(0, 40)), "short");
    add("account_id", "account:" + base64Url(filled('\x01', 31)), "not 32 bytes");
    add("account_id", "account:" + base64Url(filled('\x01')) + "=", "padding");
    add("payment_note", R"({"series":4242,"auth_id":"","credited":"300","nonce":""})",
        "a number, not a decimal string");
    add("payment_note",
        R"({"series":"04242","auth_id":")" + base64Url(authId) + R"(","credited":"300","nonce":")" + base64Url(nonce) +
            R"("})",
        "a leading zero");
    add("payment_note",
        R"({"series":"4242","auth_id":")" + base64Url(authId) + R"(","credited":"300","nonce":")" + base64Url(nonce) +
            R"(","payer":"account:x"})",
        "a payer that isn't an Account ID");
    root.set("refused", array(std::move(refused)));
  }
  return root;
}

// The published fields that hold a hedged signature: the file's own are checked by verifying them, not compared.
const std::set<std::string> HEDGED = {"encoded_hex", "statement_hex"};

std::optional<int64_t> numberOf(const common::Value& v) {
  if (const auto* i = std::get_if<int64_t>(&v)) {
    return *i;
  }
  if (const auto* u = std::get_if<uint64_t>(&v); u && *u <= static_cast<uint64_t>(INT64_MAX)) {
    return static_cast<int64_t>(*u);
  }
  return std::nullopt;
}

// Every field the generator makes is in the file with the same value, at the same place, hedged ones aside; and the
// file has nothing the generator doesn't make. `where` names the place for a failure.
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

std::string bytesOfHex(std::string_view hexText) {
  std::string out;
  for (size_t i = 0; i + 1 < hexText.size(); i += 2) {
    out += static_cast<char>(std::stoi(std::string(hexText.substr(i, 2)), nullptr, 16));
  }
  return out;
}

} // namespace

TEST(Vectors, MatchThePublishedFile) {
  std::ifstream in(PP_BANK_VECTORS_PATH, std::ios::binary);
  ASSERT_TRUE(in.good()) << PP_BANK_VECTORS_PATH;
  std::stringstream text;
  text << in.rdbuf();
  auto published = common::ParseObject(text.str());
  ASSERT_TRUE(published);
  // The calls' sections are the host tests' (src/host/tests/calls_vectors_test.cpp).
  auto formats = *published;
  formats.erase("calls");
  formats.erase("call_refused");
  expectSame(common::ObjectValue(makeVectors()), common::ObjectValue(formats), "bank_vectors");

  // The hedged signatures as published: each verifies, over the bytes the file states.
  const auto* auth = published->getObject("authorization");
  ASSERT_TRUE(auth);
  auto decoded = program::Authorization::decode(bytesOfHex(*auth->getString("encoded_hex")));
  ASSERT_TRUE(decoded);
  EXPECT_EQ(hex(decoded->signedBytes()), *auth->getString("signed_bytes_hex"));
  const auto payerKey = keyFrom(accountKeySeed(filled('\x11'), 4242));
  EXPECT_TRUE(decoded->verify(payerKey.publicKey));

  const auto* receipts = published->getObject("receipts");
  ASSERT_TRUE(receipts);
  const auto receiptKey = fromBase64Url(*receipts->getString("receipt_key_b64"));
  ASSERT_TRUE(receiptKey);
  const auto* legs = receipts->getArray("legs");
  ASSERT_TRUE(legs);
  for (const auto& leg : legs->elements) {
    const auto* o = common::asObject(leg);
    ASSERT_TRUE(o);
    auto statement = program::Statement::decode(bytesOfHex(*o->getString("statement_hex")));
    ASSERT_TRUE(statement);
    EXPECT_EQ(hex(statement->signedBytes()), *o->getString("signed_bytes_hex"));
    EXPECT_TRUE(statement->verify(*receiptKey));
  }
}

TEST(Vectors, MadeAndChecked) {
  const auto vectors = makeVectors();
  ASSERT_FALSE(vectors.empty());
  if (const char* path = std::getenv("PP_WRITE_BANK_VECTORS"); path && *path) {
    std::ofstream out(path, std::ios::binary);
    out << common::DumpJson(vectors, 2) << "\n";
    ASSERT_TRUE(out.good());
  }
}
