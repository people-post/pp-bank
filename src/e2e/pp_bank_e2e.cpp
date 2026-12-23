// The live end-to-end run's customers (projects/ledger DESIGN § 4), against a bank bound to pp-ledger's smoke network:
// alice and bob open accounts; alice takes a deposit reference and pp-client pays it into the vault; once it is final
// the bank credits it; alice pays bob; once the period's commitment is in a block, each one's `proof` opens its leaf to
// the root the series keeps. Each step waits with a deadline and says what it waits for; any failure exits 1.

#include "bank/contract/Account.h"
#include "bank/contract/Calls.h"
#include "bank/contract/Encoding.h"
#include "bank/contract/Receipt.h"
#include "bank/engine/OwnedLeaf.h"

#include "common/ValueJson.h"
#include "crypto/SodiumUtil.h"
#include "crypto/MlDsa.h"
#include "ledger/program/Owner.h"
#include "ledger/program/Statement.h"
#include "ledger/program/Tree.h"

#include <httplib.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

using namespace pp;
using bank::contract::AccountId;
using bank::contract::CallFields;
using bank::contract::SignedCall;
namespace contract = pp::bank::contract;
namespace owned = pp::ledger::program::owned;

[[noreturn]] void fail(const std::string& why) {
  std::cerr << "pp_bank_e2e: FAILED: " << why << std::endl;
  std::exit(1);
}

void say(const std::string& line) {
  std::cout << "pp_bank_e2e: " << line << std::endl;
}

int64_t nowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}

struct Options {
  std::string host = "127.0.0.1";
  int port = 0;
  std::string base = "/bank";
  std::string client;
  std::string relay;
  uint64_t payer{0};
  std::string payerKey;
  uint64_t amount{10'000};
  uint64_t paid{3'000};
  int waitS = 4 * 3600;
  /** Added to each customer's key seed: another run on the same bank opens customers of its own. */
  uint8_t seed{0};
};

/** One customer: a key, an identity seed, and the leaf it holds in the bank's tree. */
struct Customer {
  std::string name;
  std::string publicKey;
  std::string secretKey;
  std::string seed;
  AccountId id;
  std::optional<bank::engine::OwnedLeaf> leaf;
};

Customer customer(const std::string& name, char fill) {
  auto pair = crypto::MlDsa::GenerateKeyPairFromSeed(crypto::ByteVector(32, static_cast<uint8_t>(fill)));
  if (!pair) {
    fail("a key for " + name);
  }
  std::string publicKey(pair->public_key.begin(), pair->public_key.end());
  AccountId id = AccountId::ofKey(publicKey);
  return Customer{name,
                  std::move(publicKey),
                  std::string(pair->secret_key.begin(), pair->secret_key.end()),
                  std::string(32, static_cast<char>(fill + 1)),
                  std::move(id),
                  std::nullopt};
}

class Bank {
public:
  explicit Bank(const Options& o) : http_(o.host, o.port), base_(o.base) { http_.set_read_timeout(30, 0); }

  common::Object post(const std::string& call, const std::string& body, int* status = nullptr) {
    auto answer = http_.Post(base_ + "/" + call, body, "application/json");
    if (!answer) {
      fail(call + ": the bank is not reached");
    }
    if (status != nullptr) {
      *status = answer->status;
    }
    auto parsed = common::ParseObject(answer->body);
    if (!parsed) {
      fail(call + ": the answer does not read: " + answer->body);
    }
    return parsed.value();
  }
  common::Object call(const Customer& who, CallFields fields, int* status = nullptr) {
    SignedCall c{audience, who.id, std::move(fields), nowMs()};
    if (!c.sign(who.secretKey)) {
      fail("signing for " + who.name);
    }
    return post(std::string(contract::nameOf(c.call())), c.toJson(), status);
  }
  common::Object ok(const Customer& who, CallFields fields) {
    int status = 0;
    const auto name = std::string(contract::nameOf(static_cast<contract::CallName>(fields.index())));
    auto out = call(who, std::move(fields), &status);
    if (status != 200) {
      fail(name + " by " + who.name + ": " + std::to_string(status) + " " + common::DumpJson(out));
    }
    return out;
  }

  std::string audience;

private:
  httplib::Client http_;
  std::string base_;
};

uint64_t number(const common::Object& o, const std::string& key) {
  const auto text = o.getString(key);
  if (!text) {
    fail("no " + key + " in " + common::DumpJson(o));
  }
  return std::stoull(*text);
}

std::string bytes(const common::Object& o, const std::string& key) {
  const auto text = o.getString(key);
  const auto raw = text ? contract::fromBase64Url(*text) : std::nullopt;
  if (!raw) {
    fail("no " + key + " in " + common::DumpJson(o));
  }
  return *raw;
}

/** A pipe from a command's output: `popen` and `pclose`, named `_popen` and `_pclose` by MSVC. */
FILE* openPipe(const std::string& command) {
#ifdef _WIN32
  return _popen(command.c_str(), "r");
#else
  return popen(command.c_str(), "r");
#endif
}
int closePipe(FILE* pipe) {
#ifdef _WIN32
  return _pclose(pipe);
#else
  return pclose(pipe);
#endif
}

/** Runs `command`, its output; fails unless it exits 0. */
std::string run(const std::string& command) {
  std::array<char, 4096> buffer{};
  std::string out;
  std::unique_ptr<FILE, int (*)(FILE*)> pipe(openPipe(command + " 2>&1"), closePipe);
  if (!pipe) {
    fail("cannot run " + command);
  }
  while (fgets(buffer.data(), static_cast<int>(buffer.size()), pipe.get()) != nullptr) {
    out += buffer.data();
  }
  const int status = closePipe(pipe.release());
  if (status != 0) {
    fail(command + " exited " + std::to_string(status) + ":\n" + out);
  }
  return out;
}

/** The value of `label`'s line (`  label: value`) in pp-client's output; empty when none. */
std::string lineOf(const std::string& out, const std::string& label) {
  const auto at = out.find(label + ": ");
  if (at == std::string::npos) {
    return {};
  }
  const auto from = at + label.size() + 2;
  return out.substr(from, out.find('\n', from) - from);
}

/** Waits until `done()`, saying `what` each minute; fails past `seconds`. */
template <typename Done>
void waitFor(const std::string& what, int seconds, Done done) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  auto nextSay = std::chrono::steady_clock::now();
  while (!done()) {
    if (std::chrono::steady_clock::now() > end) {
      fail(what + ": not after " + std::to_string(seconds) + " s");
    }
    if (std::chrono::steady_clock::now() >= nextSay) {
      say("waiting: " + what);
      nextSay += std::chrono::minutes(1);
    }
    std::this_thread::sleep_for(std::chrono::seconds(5));
  }
}

Options parse(int argc, char** argv) {
  Options o;
  for (int i = 1; i + 1 < argc; i += 2) {
    const std::string flag = argv[i];
    const std::string value = argv[i + 1];
    if (flag == "--port") {
      o.port = std::stoi(value);
    } else if (flag == "--base") {
      o.base = value;
    } else if (flag == "--client") {
      o.client = value;
    } else if (flag == "--relay") {
      o.relay = value;
    } else if (flag == "--payer") {
      o.payer = std::stoull(value);
    } else if (flag == "--payer-key") {
      o.payerKey = value;
    } else if (flag == "--wait-s") {
      o.waitS = std::stoi(value);
    } else if (flag == "--seed") {
      o.seed = static_cast<uint8_t>(std::stoi(value));
    } else {
      fail("unknown argument " + flag);
    }
  }
  if (o.port == 0 || o.client.empty() || o.relay.empty() || o.payer == 0 || o.payerKey.empty()) {
    fail(
        "usage: pp_bank_e2e --port <bank http port> --client <pp-client> --relay <multiaddr> --payer <account> "
        "--payer-key <key file> [--base /bank] [--wait-s <s>] [--seed <n>]");
  }
  return o;
}

} // namespace

int main(int argc, char** argv) {
  const Options o = parse(argc, argv);
  Bank bank(o);
  const common::Object described = bank.post("describe", "{}");
  bank.audience = described.getString("audience").value_or("");
  const uint64_t series = number(described, "series");
  const uint64_t vault = number(described, "vault");
  const uint64_t fee = number(*described.getObject("fees"), "transfer");
  const std::string client = o.client + " -b --host " + o.relay;
  say("the bank " + bank.audience + ": series " + std::to_string(series) + ", vault " + std::to_string(vault));

  // 1. Two accounts, each leaf opened under its own chain state.
  Customer alice = customer("alice", static_cast<char>(0x21 + o.seed));
  Customer bob = customer("bob", static_cast<char>(0x41 + o.seed));
  for (Customer* c : {&alice, &bob}) {
    const std::string state = contract::accountState(c->seed, series, 0);
    const auto opened = bank.ok(*c, contract::OpenFields{std::string(1, '\x01') + c->publicKey, state, ""});
    owned::Ids ids;
    ids.kind = ledger::program::Leaf::KIND_CLAIM;
    ids.accountId = c->id.bytes();
    c->leaf.emplace(ids, state, number(opened, "period"));
    say(c->name + " opened " + c->id.text() + " in period " + std::to_string(c->leaf->period()));
  }

  // 2. Alice's reference, paid into the vault by pp-client, credited once final.
  const auto ref = bank.ok(alice, contract::DepositRefFields{std::string(32, '\x61')});
  const std::string reference = bytes(ref, "reference");
  run(client + " program vault deposit --vault " + std::to_string(vault) + " --amount " + std::to_string(o.amount) +
      " --reference " + crypto::BytesToHex(crypto::ByteVector(reference.begin(), reference.end())) + " --from " +
      std::to_string(o.payer) + " -k " + o.payerKey + " -f 1000");
  say("paid " + std::to_string(o.amount) + " into the vault for alice");
  uint64_t period = 0;
  waitFor("alice's deposit credited (once final)", o.waitS, [&] {
    const auto b = bank.ok(alice, contract::BalanceFields{});
    period = number(b, "period");
    return number(b, "available") == o.amount;
  });
  say("alice's " + std::to_string(o.amount) + " credited in period " + std::to_string(period));

  // 3. Alice pays bob.
  bank::engine::OwnedLeaf leaf = *alice.leaf;
  leaf.bringTo(period);
  const std::string nonce(32, '\x62');
  ledger::program::Authorization auth;
  auth.series = series;
  auth.domain = std::string(contract::STATEMENT_DOMAIN);
  auth.key = leaf.key();
  auth.prevDebited = 0;
  auth.decrease = o.paid + fee;
  auth.purpose = owned::creditPurposeToClaim(bob.id.bytes(), o.paid, nonce);
  if (!auth.sign(alice.secretKey)) {
    fail("alice's authorization");
  }
  const auto paid = bank.ok(alice, contract::TransferFields{"e2e-1", bob.id, o.paid, nonce, auth.encode()});
  const uint64_t paidIn = number(bank.ok(bob, contract::BalanceFields{}), "period");
  if (number(bank.ok(bob, contract::BalanceFields{}), "available") != o.paid) {
    fail("bob's balance after the transfer");
  }
  say("alice paid bob " + std::to_string(o.paid) + " in period " + std::to_string(paidIn));

  // 4. The period committed: each one's leaf opens to the root the series keeps.
  for (const Customer* c : {&alice, &bob}) {
    common::Object proof;
    waitFor("period " + std::to_string(paidIn) + "'s commitment in a block", o.waitS, [&] {
      int status = 0;
      proof = bank.call(*c, contract::ProofFields{paidIn}, &status);
      if (status == 200) {
        return true;
      }
      if (proof.getString("error").value_or("") != "busy") {
        fail("proof for " + c->name + ": " + std::to_string(status) + " " + common::DumpJson(proof));
      }
      return false;
    });
    const std::string shown = run(client + " program show " + std::to_string(series));
    const std::string root = lineOf(shown, "Its root");
    const std::string newest = lineOf(shown, "Newest commitment");
    if (newest.rfind("period " + std::to_string(paidIn) + ",", 0) != 0) {
      fail("the series' newest commitment is " + newest + ", not period " + std::to_string(paidIn));
    }
    const auto* leaves = proof.getArray("leaves");
    if (leaves == nullptr || leaves->elements.empty()) {
      fail(c->name + "'s proof holds no leaf: " + common::DumpJson(proof));
    }
    for (const auto& value : leaves->elements) {
      const auto* one = std::get_if<std::shared_ptr<common::Object>>(&value);
      if (one == nullptr || !*one) {
        fail("a leaf that is not an object");
      }
      const common::Object& l = **one;
      std::vector<std::pair<std::string, uint64_t>> credits;
      if (const auto* list = l.getArray("credits")) {
        for (const auto& cv : list->elements) {
          const auto* credit = std::get_if<std::shared_ptr<common::Object>>(&cv);
          if (credit == nullptr || !*credit) {
            fail("a credit that is not an object");
          }
          credits.emplace_back(bytes(**credit, "id"), number(**credit, "amount"));
        }
      }
      auto list = owned::creditList(credits);
      auto path = ledger::program::Path::decode(bytes(l, "path"));
      if (!list || !path) {
        fail(c->name + "'s leaf does not read");
      }
      const ledger::program::Leaf opened{
          bytes(l, "key"),
          owned::contentHash(number(l, "debited"), bytes(l, "last_auth"), number(l, "credited_before"),
                             list.value().root().hash, bytes(l, "content")),
          number(l, "amount")};
      auto top = path.value().rootFrom(opened);
      if (!top) {
        fail(c->name + "'s path: " + top.error().message);
      }
      const std::string hex = crypto::BytesToHex(crypto::ByteVector(top.value().hash.begin(), top.value().hash.end()));
      if (hex != root) {
        fail(c->name + "'s leaf opens to " + hex + ", the series keeps " + root);
      }
    }
    say(c->name + "'s proof of period " + std::to_string(paidIn) + " opens to the series' root " + root);
  }
  (void)paid;
  say("PASSED: open, deposit credited once final, transfer, commitment, proof");
  return 0;
}
