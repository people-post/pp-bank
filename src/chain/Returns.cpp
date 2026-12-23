#include "bank/chain/Returns.h"

#include "bank/chain/Proven.h"
#include "bank/chain/programs/Vault.h"

#include "ledger/program/BuiltIn.h"
#include "ledger/program/Vault.h"

namespace pp::bank::chain {

namespace vault = ledger::program::vault;
using engine::RecordKind;
using engine::SettledEffect;

Returns::Returns(ChainView& chain, uint64_t vaultId, LedgerSigner signer, std::string genesisHash)
    : chain_(chain), vault_(vaultId), signer_(std::move(signer)), genesisHash_(std::move(genesisHash)) {}

ReturnsPlan Returns::plan(const engine::Book& book) {
  ReturnsPlan out;
  out.owed = book.returnsOwed();
  for (const auto& [id, record] : book.pendingRecords()) {
    if (record.kind != RecordKind::Return) {
      continue;
    }
    if (const auto number = engine::numberOf(record.object)) {
      out.pending.emplace(*number, record);
    }
  }
  return out;
}

Roe<ReturnsRead> Returns::read(const ReturnsPlan& plan, int64_t nowS) {
  ReturnsRead out;
  if (plan.owed.empty()) {
    return out;
  }
  auto chainConfig = chain_.config();
  if (!chainConfig) {
    return chainConfig.error();
  }
  auto rules = recordRulesOf(chainConfig.value());
  if (!rules) {
    return RoeErrorBase("the chain's config: " + rules.error().message);
  }
  auto proven = chain_.account(vault_);
  if (!proven) {
    return proven.error();
  }
  const std::string what = "vault " + std::to_string(vault_);
  out.at = ReadAt{proven.value().block, proven.value().blockHash};
  auto program = programOf(proven.value());
  if (!program) {
    return RoeErrorBase(what + ": " + program.error().message);
  }
  if (!program.value() || program.value()->program != ledger::program::BuiltIn::VAULT) {
    return RoeErrorBase(what + " is not a vault");
  }
  const ledger::ProgramAccount& account = *program.value();
  auto terms = vault::Terms::decode(account.terms);
  auto state = vault::State::read(account);
  if (!terms || !state) {
    return RoeErrorBase(what + ": " + (!terms ? terms.error().message : state.error().message));
  }
  // When the proven block's slot starts: a record whose window ended before it can no longer be in a block.
  const auto& config = rules.value().configs.front();
  const int64_t blockStartS = config.genesisTime + static_cast<int64_t>(proven.value().slot * config.slotDuration);

  for (const engine::OwedReturn& owed : plan.owed) {
    auto d = vault::depositAt(account, terms.value(), state.value(), owed.deposit);
    if (!d) {
      out.stop = "deposit " + std::to_string(owed.deposit) + " is gone from " + what +
                 " with its return owed: " + d.error().message;
      return out;
    }
    const bool reached = d.value().left - d.value().returning <= owed.keep;
    const auto pending = plan.pending.find(owed.deposit);
    if (pending == plan.pending.end()) {
      if (reached) {
        // Only the bank's ledger key returns, and it journals every record before the first send.
        out.stop = "deposit " + std::to_string(owed.deposit) + " was returned with no record of the bank's";
        out.everyPiece = true;
        return out;
      }
      auto built = buildRecord(rules.value(), genesisHash_, signer_,
                               programs::returnCall(vault_, programs::DepositReturn{owed.deposit, owed.keep}), nowS);
      if (!built) {
        const std::string which = "deposit " + std::to_string(owed.deposit) + "'s return";
        out.stop = refusedStop(which, built.error());
        if (!out.stop.empty()) {
          return out;
        }
        return RoeErrorBase(which + ": " + built.error().message);
      }
      out.built.push_back(BuiltReturn{owed.deposit, std::move(built.value())});
    } else if (reached) {
      out.settle.push_back(Settle{pending->second.id, SettledEffect::Outcome::Included, proven.value().block});
    } else if (blockStartS > pending->second.untilSec) {
      out.settle.push_back(Settle{pending->second.id, SettledEffect::Outcome::Dead, 0});
    }
  }
  return out;
}

Roe<std::vector<engine::RecordEffect>> Returns::apply(engine::Bank& bank, const ReturnsRead& read) {
  if (!read.stop.empty()) {
    return std::vector<engine::RecordEffect>();
  }
  for (const Settle& s : read.settle) {
    if (bank.book().pendingRecords().count(s.id) == 0) {
      continue; // settled by an earlier read
    }
    if (auto settled = bank.recordSettled(s.id, s.outcome, s.height); !settled) {
      return RoeErrorBase("record " + std::to_string(s.id) + ": " + settled.error().message);
    }
  }
  for (const BuiltReturn& b : read.built) {
    auto journaled =
        bank.recordBuilt(RecordKind::Return, engine::objectOf(b.deposit), b.record.bytes, b.record.untilSec);
    if (!journaled) {
      return RoeErrorBase("deposit " + std::to_string(b.deposit) + "'s return: " + journaled.error().message);
    }
  }
  std::vector<engine::RecordEffect> toSend;
  for (const auto& [number, record] : plan(bank.book()).pending) {
    toSend.push_back(record);
  }
  return toSend;
}

std::vector<ReturnSent> Returns::send(const std::vector<engine::RecordEffect>& records) {
  std::vector<ReturnSent> out;
  for (const engine::RecordEffect& record : records) {
    out.push_back(ReturnSent{engine::numberOf(record.object).value_or(0), chain_.send(record.bytes)});
  }
  return out;
}

} // namespace pp::bank::chain
