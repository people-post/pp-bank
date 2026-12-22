#ifndef PP_BANK_ENGINE_TESTS_TEST_BANK_H
#define PP_BANK_ENGINE_TESTS_TEST_BANK_H

// What the engine's tests share: a bank's book, people with keys, and the authorizations they sign.

#include "bank/contract/Receipt.h"
#include "bank/engine/Book.h"

#include "crypto/MlDsa.h"

#include <gtest/gtest.h>

namespace pp::bank::engine::test_bank {

using contract::AccountId;
using contract::CallFields;
using contract::CallName;
using contract::SignedCall;
namespace program = pp::ledger::program;
namespace owned = pp::ledger::program::owned;

constexpr uint64_t SERIES = 7;
constexpr uint64_t VAULT = 9;
/** One slot a second, a period 100 slots: period `n` is `[n · 100 000, (n + 1) · 100 000)` ms. */
constexpr int64_t PERIOD_MS = 100'000;

struct Person {
  std::string publicKey;
  std::string secretKey;
  AccountId id;
};

inline Person person(char fill) {
  auto pair = crypto::MlDsa::GenerateKeyPairFromSeed(crypto::ByteVector(32, static_cast<uint8_t>(fill)));
  EXPECT_TRUE(pair);
  std::string pub(pair->public_key.begin(), pair->public_key.end());
  return {pub, std::string(pair->secret_key.begin(), pair->secret_key.end()), AccountId::ofKey(pub)};
}

inline std::string filled(char c) {
  return std::string(32, c);
}

/** The test book: periods of 100 slots of 1 s; with `closesByChain`, closed by the chain's deposits (phase 3). */
inline Book makeBook(uint64_t series = SERIES, bool closesByChain = false) {
  program::series::Terms terms;
  terms.startSlot = 0;
  terms.periodSlots = 100;
  terms.kept = 16;
  BookConfig config{series,
                    VAULT,
                    {{CallName::Transfer, 2},
                     {CallName::Hold, 1},
                     {CallName::Capture, 1},
                     {CallName::Release, 1},
                     {CallName::Refund, 1},
                     {CallName::Withdraw, 3},
                     {CallName::Move, 1}},
                    5000,
                    person('\x50').id,
                    filled('\x51'),
                    0};
  config.closesByChain = closesByChain;
  return Book(config, Periods(terms, SlotClock{0, 1000}));
}

inline std::string authorize(const Person& who, const OwnedLeaf& leaf, uint64_t decrease, std::string purpose,
                             uint64_t series = SERIES) {
  program::Authorization auth;
  auth.series = series;
  auth.domain = std::string(contract::STATEMENT_DOMAIN);
  auth.key = leaf.key();
  auth.prevDebited = leaf.debited();
  auth.decrease = decrease;
  auth.purpose = std::move(purpose);
  EXPECT_TRUE(auth.sign(who.secretKey));
  return auth.encode();
}

inline SignedCall call(const Person& who, CallFields fields) {
  return SignedCall{"bank", who.id, std::move(fields), 0};
}

} // namespace pp::bank::engine::test_bank

#endif
