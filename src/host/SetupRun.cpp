#include "bank/host/SetupRun.h"

#include "bank/host/BankNode.h"
#include "bank/host/DataFolder.h"
#include "bank/host/LedgerClient.h"

#include "OutsideText.h"

#include "bank/chain/Records.h"
#include "bank/chain/RefusalWatch.h"

#include "crypto/SodiumUtil.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <thread>

namespace pp::bank::host {

namespace {

uint32_t narrow(uint64_t value) {
  return static_cast<uint32_t>(std::min<uint64_t>(value, std::numeric_limits<uint32_t>::max()));
}

} // namespace

chain::SetupTerms setupTermsOf(const HostConfig& config, const std::string& receiptPublicKey) {
  chain::SetupTerms t;
  t.ledgerAccount = config.ledger ? config.ledger->account : 0;
  t.series = config.book.series;
  t.vault = config.book.vault;
  t.bond = config.book.bond;
  t.startSlot = config.book.startSlot;
  t.periodSlots = config.book.periodSlots;
  t.deadlineSlots = config.book.deadlineSlots;
  t.graceSlots = config.book.graceSlots;
  t.kept = narrow(config.book.kept);
  t.clock = config.book.clock;
  t.leastDeposit = config.book.leastDeposit;
  t.lateFee = config.setup.lateFee;
  t.depositsKept = config.setup.depositsKept;
  t.payoutsKept = config.setup.payoutsKept;
  t.receiptKey = receiptPublicKey;
  t.stake = config.setup.stake;
  t.checkWindowSlots = config.setup.checkWindowSlots;
  t.releaseDelaySlots = config.setup.releaseDelaySlots;
  t.proverShare = config.setup.proverShare;
  t.rentPeriods = config.setup.rentPeriods;
  t.rentWeeks = config.ledger ? config.ledger->rentWeeks : 0;
  return t;
}

SetupEnd stepSetup(chain::Setup& setup, chain::ChainView& chain, engine::Bank& bank,
                   const std::function<int64_t()>& nowS, const std::function<bool()>& interrupted,
                   const std::function<void()>& pause, const std::function<void(const std::string&)>& say) {
  chain::UntilFinal held;
  // Its records refused by name (DESIGN § 2, "A refusal is a node's word; the stop is the bank's"): memory only.
  chain::RefusalWatch refusals;
  std::string said;
  // A line may carry the chain's or a node's words: said as one clean line (OutsideText.h).
  const auto tell = [&](const std::string& words) {
    std::string line = outsideText(words);
    if (line != said) {
      say(line);
      said = std::move(line);
    }
  };
  while (!interrupted()) {
    auto read = setup.read(setup.plan(bank.book()), nowS());
    if (!read) {
      tell("reading the chain: " + read.error().message);
      pause();
      continue;
    }
    if (!read.value().stop.empty()) {
      tell(read.value().stop);
      return SetupEnd::Stopped;
    }
    // Settled for good only on a read whose block is final and still the chain's (DESIGN § 2, "Settled on final
    // reads").
    auto status = chain.status();
    if (!status) {
      tell("reading the chain: " + status.error().message);
      pause();
      continue;
    }
    held.offer(read.value().at, chain::Concluded{read.value().settle, {}, {}});
    const std::vector<chain::Settle> shown = read.value().settle;
    auto final = held.take(chain, status.value().finalized);
    if (!final) {
      tell("reading the chain: " + final.error().message);
      pause();
      continue;
    }
    read.value().settle = std::move(final.value().settle);
    refusals.settled(read.value().settle);
    auto toSend = chain::Setup::apply(bank, read.value());
    if (!toSend) {
      tell("the journal: " + toSend.error().message);
      return SetupEnd::Stopped;
    }
    // Not one the newest read shows in a block, nor one past its window (chain::stillOpen).
    const std::vector<engine::RecordEffect> open = chain::stillOpen(std::move(toSend.value()), shown, nowS());
    for (const chain::Disputed& d : refusals.rebuilt(open)) {
      tell(d.why);
      if (d.second) {
        return SetupEnd::Stopped;
      }
    }
    const std::vector<chain::SendResult> results = setup.send(open);
    refusals.sent(open, results);
    refusals.stepped();
    for (const chain::SendResult& sent : results) {
      if (sent.sent == chain::Sent::Refused) {
        tell("the chain refused a record: " + sent.message);
      }
    }
    if (read.value().done) {
      tell("the series, the vault and the bond are made, each in a final block");
      return SetupEnd::Done;
    }
    if (!read.value().waits.empty()) {
      tell(read.value().waits);
    }
    pause();
  }
  return SetupEnd::Interrupted;
}

Roe<SetupEnd> runSetup(const HostConfig& config, const std::function<bool()>& interrupted,
                       const std::function<void(const std::string&)>& say) {
  if (auto checked = checkSetupConfig(config); !checked) {
    return checked.error();
  }
  auto folder = DataFolder::open(config.dataDir);
  if (!folder) {
    return folder.error();
  }
  auto bank = openBank(config, *folder.value());
  if (!bank) {
    return bank.error();
  }
  auto key = ledgerKeyOf(*config.ledger, folder.value()->seeds().ledger);
  if (!key) {
    return key.error();
  }
  BankNode node;
  if (auto started = node.startMesh(config.mesh, folder.value()->seeds().transport); !started) {
    return started.error();
  }
  auto client = LedgerClient::open(node, *config.ledger, key.value().genesisHash);
  if (!client) {
    return client.error();
  }
  say("the bank's ledger key: " +
      crypto::BytesToHex(crypto::ByteVector(key.value().publicKey.begin(), key.value().publicKey.end())));
  chain::Setup setup(client.value()->view(), setupTermsOf(config, bank.value()->receiptPublicKey()),
                     chain::LedgerSigner{config.ledger->account, key.value().publicKey, key.value().secretKey},
                     key.value().genesisHash);
  const auto every = config.ledger->step;
  const auto end = stepSetup(
      setup, client.value()->view(), *bank.value(),
      [] {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
      },
      interrupted,
      [&] {
        for (auto waited = std::chrono::milliseconds(0); waited < every && !interrupted();
             waited += std::chrono::milliseconds(100)) {
          std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
      },
      say);
  client.value().reset();
  node.stop();
  return end;
}

Roe<std::string> closeBank(const HostConfig& config, std::optional<uint64_t> last, int64_t nowMs) {
  if (!config.ledger) {
    return Error("closing: the bank commits to no ledger");
  }
  auto folder = DataFolder::open(config.dataDir);
  if (!folder) {
    return folder.error();
  }
  auto bank = openBank(config, *folder.value());
  if (!bank) {
    return bank.error();
  }
  // The chain closes the book's periods: the one open now is the first it hasn't closed.
  const uint64_t period = last.value_or(bank.value()->book().firstOpen());
  auto closing = bank.value()->closing(period, nowMs);
  if (!closing) {
    return Error(closing.error().message);
  }
  return "the bank closes with period " + std::to_string(closing.value().last) +
         ": new accounts and deposit references are refused now, every entry once it ends; the ledger link does the "
         "rest when the bank runs";
}

} // namespace pp::bank::host
