#include "bank/chain/Setup.h"

#include "bank/chain/Proven.h"

#include "crypto/SodiumUtil.h"
#include "ledger/chain/RecordHandler.h"
#include "ledger/chain/TxFees.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/ledger/AccountIds.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Bytes.h"

#include <algorithm>
#include <array>
#include <functional>
#include <limits>
#include <memory>

namespace pp::bank::chain {

namespace bond = ledger::program::bond;
namespace series = ledger::program::series;
namespace vault = ledger::program::vault;
using engine::RecordKind;
using engine::SettledEffect;
using ledger::program::BuiltIn;

namespace {

constexpr uint64_t WEEK_SECONDS = 7ULL * 24 * 3600;

uint64_t slotsOf(uint64_t seconds, uint64_t slotDuration) {
  const uint64_t d = std::max<uint64_t>(slotDuration, 1);
  return seconds / d + (seconds % d != 0 ? 1 : 0);
}

ledger::ProgramAccount accountOf(const ledger::operation::ProgramAccountSpec& spec) {
  ledger::ProgramAccount made;
  made.program = spec.program;
  made.terms = spec.terms;
  made.onEnd = spec.onEnd;
  made.capacity = spec.capacity;
  made.held = spec.held;
  return made;
}

ledger::program::NewAccount newAccountOf(const ledger::operation::ProgramAccountSpec& spec) {
  return ledger::program::NewAccount{spec.program, spec.terms, spec.onEnd, spec.capacity, spec.amount, spec.held};
}

/** What one of the three is on the chain. */
enum class Found : uint8_t {
  Absent,
  /** There, the program and the terms the setup makes. */
  Ours,
  /** There, and not what the setup makes: a stranger's, or the bank's under other terms. */
  Other,
};

/** The three in order: its id, its name, and the account the setup makes. */
struct Step {
  uint64_t id{0};
  std::string what;
  ledger::operation::ProgramAccountSpec spec;
};

/**
 * The rent that pays `spec`'s renewals from `slot` through `until` under each config in force, the larger: a
 * config's rent per renewal is its size fee on the account at its capacity (PG008).
 */
Roe<uint64_t> rentFor(const RecordRules& rules, const ledger::operation::ProgramAccountSpec& spec, uint64_t until,
                      uint64_t slot) {
  uint64_t most = 0;
  for (const auto& config : rules.configs) {
    auto rent = ledger::chain_tx::programRentFee(config, accountOf(spec));
    if (!rent) {
      return RoeErrorBase("its rent: " + rent.error().message);
    }
    const auto through = series::rentThrough(until, slot, rent.value(), networkOf(config));
    if (!through) {
      return RoeErrorBase("its rent through slot " + std::to_string(until) + " is out of range");
    }
    most = std::max(most, *through);
  }
  return most;
}

/**
 * `spec` made by `signer`, its window opening a minute before `nowS`: the fee the larger any config asks, the size
 * fee on the record and the new account's charge (its first rent and the new-account fee).
 */
Roe<std::pair<BuiltRecord, uint64_t>> buildCreate(const RecordRules& rules, const std::string& genesisHash,
                                                  const LedgerSigner& signer,
                                                  const ledger::operation::ProgramAccountSpec& spec, int64_t nowS) {
  namespace op = ledger::operation;
  op::Common common;
  common.networkId = rules.networkId;
  common.genesisHash = genesisHash;
  common.signers.account = signer.account;
  common.signers.publicKeys = {signer.publicKey};
  common.window = op::windowFrom(nowS, rules.windowSeconds);
  common.idempotentId = engine::recordId(RecordKind::Setup, engine::objectOf(spec.id));
  common.createdAt = nowS;

  auto priced = op::programCreate(common, spec, 0);
  if (!priced) {
    return RoeErrorBase("the record: " + priced.error().message);
  }
  auto typed = priced.value().record.decode();
  if (!typed) {
    return RoeErrorBase("the record does not decode: " + typed.error().message);
  }
  uint64_t fee = 0;
  for (const auto& config : rules.configs) {
    auto size = ledger::minimumFeeFor(config, typed.value());
    auto rent = ledger::chain_tx::programRentFee(config, accountOf(spec));
    if (!size || !rent) {
      return RoeErrorBase("the record's fee: " + (size ? rent.error().message : size.error().message));
    }
    if (rent.value() > std::numeric_limits<uint64_t>::max() - config.newAccountFee) {
      return RoeErrorBase("the record's fee overflows");
    }
    fee = std::max({fee, size.value(), rent.value() + config.newAccountFee});
  }
  auto built = op::programCreate(common, spec, fee);
  if (!built) {
    return RoeErrorBase("the record: " + built.error().message);
  }
  if (auto signedBy = op::sign(built.value(), signer.secretKey); !signedBy) {
    return RoeErrorBase("the record's signature: " + signedBy.error().message);
  }
  auto record = op::signedRecord(built.value());
  if (!record) {
    return RoeErrorBase("the record: " + record.error().message);
  }
  return std::make_pair(BuiltRecord{ledger::utl::binaryPack(record.value()), common.idempotentId, common.window.until},
                        fee);
}

uint64_t nativeOf(const ProvenAccount& account) {
  if (!account.wallet) {
    return 0;
  }
  const auto it = account.wallet->mBalances.find(ledger::AccountIds::ID_GENESIS);
  return it == account.wallet->mBalances.end() || it->second < 0 ? 0 : static_cast<uint64_t>(it->second);
}

/** A series the configuration makes: what it names; a 0 it leaves to the network matches whatever the network gave. */
bool seriesOurs(const series::Terms& on, const SetupTerms& t) {
  return on.owner == t.ledgerAccount && on.startSlot == t.startSlot && on.periodSlots == t.periodSlots &&
         on.deadlineSlots == t.deadlineSlots && on.graceSlots == t.graceSlots && on.kept == t.kept &&
         on.domain == SERIES_DOMAIN && on.bond == t.bond && on.vault == t.vault &&
         (t.lateFee == 0 || on.lateFee == t.lateFee);
}

/** A bond the configuration makes for the series made: as for the series, a 0 matches what the network gave. */
bool bondOurs(const bond::Terms& on, const bond::Terms& made, const SetupTerms& t) {
  return on.owner == made.owner && on.series == made.series && on.keys == made.keys && on.faults == made.faults &&
         on.payTo == made.payTo && on.vault == made.vault && on.seriesTerms == made.seriesTerms &&
         (t.checkWindowSlots == 0 || on.checkWindowSlots == t.checkWindowSlots) &&
         (t.releaseDelaySlots == 0 || on.releaseDelaySlots == t.releaseDelaySlots) &&
         (t.rentPeriods == 0 || on.rentPeriods == t.rentPeriods) &&
         (!t.proverShare || on.proverShare == *t.proverShare);
}

/**
 * What the chain asks of every new program account before its program's own check (pp-ledger's `checkNewAccount`,
 * ProgramEngine): a user id, the program on and open to new accounts, where its balances go, no more held than funded,
 * its size within the network's limit. Empty when it holds under `config`.
 */
std::string newAccountFault(const ledger::BlockChainConfig& config, const ledger::operation::ProgramAccountSpec& spec) {
  namespace ids = ledger;
  if (spec.id < ids::AccountIds::ID_FIRST_USER || spec.id >= ids::AccountIds::ID_LIMIT) {
    return "a program account takes a user id: configure another";
  }
  if (!config.programs.isEnabled(spec.program)) {
    return "programs are not on this network (program " + std::to_string(spec.program) + ")";
  }
  if (config.programs.isClosed(spec.program)) {
    return "program " + std::to_string(spec.program) + " is closed to new accounts on this network";
  }
  if (spec.onEnd >= ids::AccountIds::ID_LIMIT || spec.onEnd == spec.id ||
      (spec.onEnd != ids::AccountIds::ID_RECYCLE && spec.onEnd < ids::AccountIds::ID_FIRST_USER)) {
    return "its balances at its end go to no account the chain takes";
  }
  if (spec.amount > ledger::program::kMaxAmount || spec.held > spec.amount) {
    return "it would hold more than it is funded with";
  }
  if (auto rent = ledger::chain_tx::programRentFee(config, accountOf(spec)); !rent) {
    return rent.error().message;
  }
  return {};
}

std::string hexOf(const std::string& bytes) {
  return crypto::BytesToHex(crypto::ByteVector(bytes.begin(), bytes.end()));
}

} // namespace

Roe<SetupMade> setupMade(const SetupTerms& terms, const RecordRules& rules, const series::Terms* madeSeries) {
  SetupMade out;
  uint32_t lateFee = terms.lateFee;
  uint64_t checkWindow = terms.checkWindowSlots;
  uint64_t releaseDelay = terms.releaseDelaySlots;
  uint32_t rentPeriods = terms.rentPeriods;
  uint32_t proverShare = terms.proverShare.value_or(std::numeric_limits<uint32_t>::max());
  for (const auto& config : rules.configs) {
    const ledger::program::Network net = networkOf(config);
    auto sp = ledger::program::paramsOf<series::Params>(net, BuiltIn::SERIES);
    auto bp = ledger::program::paramsOf<bond::Params>(net, BuiltIn::BOND);
    if (!sp || !bp) {
      return RoeErrorBase("the chain's config: " + (!sp ? sp.error().message : bp.error().message));
    }
    if (terms.lateFee == 0) {
      lateFee = std::max(lateFee, sp.value().lateFeeMin);
    }
    if (terms.checkWindowSlots == 0) {
      checkWindow = std::max(checkWindow, slotsOf(bp.value().checkWindowMinSeconds, net.slotDuration));
    }
    if (terms.releaseDelaySlots == 0) {
      releaseDelay = std::max(releaseDelay, slotsOf(bp.value().releaseDelayMinSeconds, net.slotDuration));
    }
    if (terms.rentPeriods == 0) {
      rentPeriods = std::max(rentPeriods, bp.value().minRentPeriods);
    }
    if (!terms.proverShare) {
      proverShare = std::min(proverShare, bp.value().proverShareMax);
    }
    if (madeSeries != nullptr) {
      continue; // the series is made: its terms are the chain's now, whatever room today's config leaves
    }
    // A deposit final, its return landing and final, all before the commitment that counts it is due.
    const uint64_t room = (terms.periodSlots + terms.deadlineSlots) * std::max<uint64_t>(config.slotDuration, 1);
    const uint64_t needs =
        2 * config.finalitySeconds + static_cast<uint64_t>(std::max<int64_t>(rules.windowSeconds, 0));
    if (terms.periodSlots > (uint64_t{1} << 40) || terms.deadlineSlots > (uint64_t{1} << 40) || needs >= room) {
      return RoeErrorBase("the series' period and deadline (" + std::to_string(room) +
                          " s) leave no room for finality twice and a record's window (" + std::to_string(needs) +
                          " s)");
    }
  }

  series::Terms& s = out.series;
  if (madeSeries != nullptr) {
    s = *madeSeries;
  } else {
    s.owner = terms.ledgerAccount;
    s.startSlot = terms.startSlot;
    s.periodSlots = terms.periodSlots;
    s.deadlineSlots = terms.deadlineSlots;
    s.graceSlots = terms.graceSlots;
    s.kept = terms.kept;
    s.domain = std::string(SERIES_DOMAIN);
    s.bond = terms.bond;
    s.lateFee = lateFee;
    s.vault = terms.vault;
  }
  const std::string seriesHash = series::termsHash(s.encode());

  vault::Terms& v = out.vault;
  v.owner = terms.ledgerAccount;
  v.series = terms.series;
  v.bond = terms.bond;
  v.seriesTerms = seriesHash;
  v.depositsKept = terms.depositsKept;
  v.payoutsKept = terms.payoutsKept;
  v.minDeposit = terms.leastDeposit;

  bond::Terms& b = out.bond;
  b.owner = terms.ledgerAccount;
  b.series = terms.series;
  b.keys = {terms.receiptKey};
  b.faults = bond::Terms::ALL_FAULTS;
  b.proverShare = proverShare;
  b.payTo = 0;
  b.releaseDelaySlots = releaseDelay;
  b.rentPeriods = rentPeriods;
  b.checkWindowSlots = checkWindow;
  b.seriesTerms = seriesHash;
  b.vault = terms.vault;
  for (const auto& config : rules.configs) {
    const auto needed = bond::timelyPeriodsNeeded(s, checkWindow, networkOf(config));
    if (!needed || *needed > std::numeric_limits<uint32_t>::max()) {
      return RoeErrorBase("the bond's timely periods run past any count");
    }
    b.timelyPeriods = std::max(b.timelyPeriods, static_cast<uint32_t>(*needed));
  }
  return out;
}

Setup::Setup(ChainView& chain, SetupTerms terms, LedgerSigner signer, std::string genesisHash)
    : chain_(chain), terms_(std::move(terms)), signer_(std::move(signer)), genesisHash_(std::move(genesisHash)) {}

SetupPlan Setup::plan(const engine::Book& book) const {
  SetupPlan out;
  for (const auto& [id, record] : book.pendingRecords()) {
    if (record.kind != RecordKind::Setup) {
      continue;
    }
    if (const auto account = engine::numberOf(record.object)) {
      out.pending.emplace(*account, record);
    }
  }
  for (const uint64_t account : {terms_.series, terms_.vault, terms_.bond}) {
    if (book.includedAt(engine::recordId(RecordKind::Setup, engine::objectOf(account)))) {
      out.made.insert(account);
    }
  }
  out.followed = book.followed().has_value();
  return out;
}

Roe<SetupRead> Setup::read(const SetupPlan& plan, int64_t nowS) {
  SetupRead out;
  auto status = chain_.status();
  if (!status) {
    return status.error();
  }
  if (!status.value().stop.empty()) {
    out.stop = status.value().stop;
    return out;
  }
  auto chainConfig = chain_.config();
  if (!chainConfig) {
    return chainConfig.error();
  }
  // Before anything is made: a series whose periods the book places by another scale would be wrong from its start.
  if (auto scale = slotScaleStop(terms_.clock, chainConfig.value()); !scale.empty()) {
    out.stop = scale;
    return out;
  }
  auto rules = recordRulesOf(chainConfig.value());
  if (!rules) {
    return RoeErrorBase("the chain's config: " + rules.error().message);
  }
  // Programs are off on a network until its config switches them on: a record would only be refused. Off in a config
  // pending, or in force with none pending: a stop; off in force, on in a config pending: it waits for that one.
  const auto& configs = rules.value().configs;
  for (size_t i = configs.size(); i-- > 0;) {
    for (const uint64_t program : {BuiltIn::SERIES, BuiltIn::VAULT, BuiltIn::BOND}) {
      if (configs[i].programs.isEnabled(program) && !configs[i].programs.isClosed(program)) {
        continue;
      }
      const std::string off =
          "programs are not on this network, or take no new accounts (program " + std::to_string(program) + ")";
      if (i == 0 && configs.size() > 1) {
        out.waits = "the setup waits for the config pending: " + off + " in the one in force";
      } else {
        out.stop = off;
      }
      return out;
    }
  }

  // The bank's ledger account first: the operator makes it, keyed by the ledger key alone, and funds it.
  auto ledgerAccount = chain_.account(terms_.ledgerAccount);
  if (!ledgerAccount) {
    return ledgerAccount.error();
  }
  const std::string account = "ledger account " + std::to_string(terms_.ledgerAccount);
  if (!ledgerAccount.value().wallet) {
    out.waits = account + " is not on the chain: make it, keyed by " + hexOf(signer_.publicKey) + " alone";
    return out;
  }
  const ledger::Wallet& wallet = *ledgerAccount.value().wallet;
  if (wallet.publicKeys != std::vector<std::string>{signer_.publicKey} || wallet.minSignatures != 1) {
    out.stop = account + " is not keyed by the bank's ledger key alone (" + hexOf(signer_.publicKey) + ")";
    return out;
  }

  // The three as the chain has them, each read once; the read's block is the newest of their proofs, each at the checked
  // tip (a proof below it is refused), so its slot is the tip's.
  const std::array<std::pair<uint64_t, uint64_t>, 3> ids{std::pair{terms_.series, uint64_t{BuiltIn::SERIES}},
                                                         std::pair{terms_.vault, uint64_t{BuiltIn::VAULT}},
                                                         std::pair{terms_.bond, uint64_t{BuiltIn::BOND}}};
  std::map<uint64_t, ProvenAccount> proven;
  std::map<uint64_t, std::optional<ledger::ProgramAccount>> programs;
  uint64_t atSlot = 0;
  for (const auto& [id, program] : ids) {
    auto read = chain_.account(id);
    if (!read) {
      return read.error();
    }
    if (read.value().block >= out.at.height) {
      out.at = ReadAt{read.value().block, read.value().blockHash};
    }
    atSlot = std::max(atSlot, read.value().slot);
    auto p = programOf(read.value());
    programs.emplace(id, p ? p.value() : std::nullopt);
    proven.emplace(id, std::move(read.value()));
  }
  const auto found = [&](uint64_t id, uint64_t program, const std::function<bool(const std::string&)>& ours) {
    if (!proven.at(id).wallet) {
      return Found::Absent;
    }
    const auto& p = programs.at(id);
    return p && p->program == program && ours(p->terms) ? Found::Ours : Found::Other;
  };

  // Once made, the series is the chain's: the vault and the bond are made for it as it is, not as today's config would
  // make it again.
  std::optional<series::Terms> madeSeries;
  const Found seriesFound = found(terms_.series, BuiltIn::SERIES, [&](const std::string& bytes) {
    auto decoded = series::Terms::decode(bytes);
    if (decoded && seriesOurs(decoded.value(), terms_)) {
      madeSeries = decoded.value();
      return true;
    }
    return false;
  });
  auto made = setupMade(terms_, rules.value(), madeSeries ? &*madeSeries : nullptr);
  if (!made) {
    out.stop = made.error().message;
    return out;
  }
  std::map<uint64_t, Found> found3;
  found3[terms_.series] = seriesFound;
  found3[terms_.vault] = found(terms_.vault, BuiltIn::VAULT,
                               [&](const std::string& bytes) { return bytes == made.value().vault.encode(); });
  found3[terms_.bond] = found(terms_.bond, BuiltIn::BOND, [&](const std::string& bytes) {
    auto decoded = bond::Terms::decode(bytes);
    return decoded && bondOurs(decoded.value(), made.value().bond, terms_);
  });
  // A bond made with the configured terms but another stake: the configuration no longer says what the chain holds.
  // Only while it is open: its held is the stake it was made with until a slash, a settle or a release changes both
  // (pp-ledger's bond program), and one no longer open is no longer the setup's.
  if (found3[terms_.bond] == Found::Ours) {
    const ledger::ProgramAccount& b = *programs.at(terms_.bond);
    const auto state = bond::State::read(b);
    if (!state) {
      // Made with the configured terms, but its state unreadable: what it holds can't be judged, so no guess.
      out.stop = "bond " + std::to_string(terms_.bond) + ": its state does not read (" + state.error().message +
                 "): configure another id, or check the pinned pp-ledger";
      return out;
    }
    if (state.value().status == bond::Status::Open && b.held != terms_.stake) {
      out.stop = "bond " + std::to_string(terms_.bond) + " holds " + std::to_string(b.held) + ", not setup.stake (" +
                 std::to_string(terms_.stake) + "): set setup.stake to what it holds, or configure another id";
      return out;
    }
  }

  const auto& config = rules.value().configs.front();
  const uint64_t slotDuration = std::max<uint64_t>(config.slotDuration, 1);
  // Each account's rent through what its series needs once made (PG046), and the weeks ahead beyond.
  uint64_t until = 0;
  for (const auto& c : rules.value().configs) {
    const auto lives = series::livesThrough(made.value().series, 0, made.value().bond.checkWindowSlots, networkOf(c));
    if (!lives) {
      out.stop = "the series' windows run past any slot";
      return out;
    }
    until = std::max(until, *lives + slotsOf(terms_.rentWeeks * WEEK_SECONDS, std::max<uint64_t>(c.slotDuration, 1)));
  }

  namespace op = ledger::operation;
  std::array<Step, 3> steps{
      Step{terms_.series, "the series",
           op::ProgramAccountSpec{terms_.series, BuiltIn::SERIES, made.value().series.encode(), terms_.ledgerAccount,
                                  made.value().series.capacityNeeded(), 0, 0}},
      Step{terms_.vault, "the vault",
           op::ProgramAccountSpec{terms_.vault, BuiltIn::VAULT, made.value().vault.encode(),
                                  ledger::AccountIds::ID_RECYCLE, vault::capacityNeeded(made.value().vault), 0, 0}},
      Step{
          terms_.bond, "the bond",
          op::ProgramAccountSpec{terms_.bond, BuiltIn::BOND, made.value().bond.encode(), ledger::AccountIds::ID_RECYCLE,
                                 bond::capacityNeeded(made.value().bond), terms_.stake, terms_.stake}}};
  const bool final = out.at.height <= status.value().finalized;
  // When the newest proof's slot starts: a record whose window ended before it can no longer be in a block.
  const int64_t blockStartS = config.genesisTime + static_cast<int64_t>(atSlot * config.slotDuration);

  bool before = true; // every account before this one made, in a final block
  size_t done = 0;
  for (const Step& step : steps) {
    const std::string what = step.what + " (" + std::to_string(step.id) + ")";
    const auto pending = plan.pending.find(step.id);
    const Found f = found3.at(step.id);
    if (f == Found::Other) {
      out.stop = "account " + std::to_string(step.id) + " is not " + step.what +
                 " the configuration makes: configure another id";
      return out;
    }
    if (f == Found::Ours) {
      if (pending != plan.pending.end()) {
        out.settle.push_back(Settle{pending->second.id, SettledEffect::Outcome::Included, out.at.height});
      }
      if (plan.made.count(step.id) == 0 && !(final && pending == plan.pending.end())) {
        out.waits = what + " is in a block, not a final one yet";
        before = false;
      } else {
        ++done;
      }
      continue;
    }
    // Absent.
    if (pending != plan.pending.end()) {
      if (blockStartS > pending->second.untilSec) {
        out.settle.push_back(Settle{pending->second.id, SettledEffect::Outcome::Dead, 0});
        out.waits = what + "'s record ran out of its window: built again";
      } else if (out.waits.empty()) {
        out.waits = what + " is sent, not in a block yet";
      }
      before = false;
      continue;
    }
    if (!before || out.built) {
      before = false;
      continue;
    }
    before = false;
    // Its turn: funded through its rent, checked by the program's own `checkCreate` under every config in force.
    Step make = step;
    // The slot of the newest proven read, never the relay's word: rent is paid through from there.
    auto rent = rentFor(rules.value(), make.spec, until, atSlot);
    if (!rent) {
      // From the config alone (the account at its capacity too large, say): the same every read.
      out.stop =
          what + ": the chain would refuse it: " + rent.error().message +
          (step.spec.program == BuiltIn::VAULT ? " (setup.deposits_kept and setup.payouts_kept size the vault)" : "");
      return out;
    }
    if (rent.value() > std::numeric_limits<uint64_t>::max() - make.spec.held) {
      out.stop = what + ": its stake and rent overflow";
      return out;
    }
    make.spec.amount = make.spec.held + rent.value();
    const ledger::program::Now now{out.at.height, atSlot,
                                   config.genesisTime + static_cast<int64_t>(atSlot * slotDuration), 0};
    // What each config, in force and pending, says of it: empty when it takes it.
    const auto faultUnder = [&](const ledger::BlockChainConfig& c) -> std::string {
      if (std::string fault = newAccountFault(c, make.spec); !fault.empty()) {
        return fault;
      }
      const ledger::program::Network net = networkOf(c);
      const auto readAccount = [&](uint64_t id) -> ledger::program::Roe<ledger::program::AccountView> {
        const auto it = proven.find(id);
        if (it == proven.end() || !it->second.wallet) {
          return ledger::program::Error("account " + std::to_string(id) + " is not there");
        }
        auto program = programOf(it->second);
        if (!program || !program.value()) {
          return ledger::program::Error("account " + std::to_string(id) + " is not a program account");
        }
        return viewOf(it->second, *program.value());
      };
      const auto rentOf = [&c](const ledger::program::NewAccount& asked) -> ledger::program::Roe<uint64_t> {
        ledger::ProgramAccount a;
        a.program = asked.program;
        a.terms = asked.terms;
        a.onEnd = asked.onEnd;
        a.capacity = asked.capacity;
        a.held = asked.held;
        auto r = ledger::chain_tx::programRentFee(c, a);
        if (!r) {
          return ledger::program::Error(r.error().message);
        }
        return r.value();
      };
      const ledger::program::NewAccount asked = newAccountOf(make.spec);
      const ledger::program::Creation creation{asked, step.id, terms_.ledgerAccount, true,
                                               now,   net,     readAccount,          rentOf};
      ledger::program::Roe<void> allowed;
      if (step.spec.program == BuiltIn::SERIES) {
        allowed = series::Program{}.checkCreate(creation);
      } else if (step.spec.program == BuiltIn::VAULT) {
        allowed = vault::Program{}.checkCreate(creation);
      } else {
        allowed = bond::Program{}.checkCreate(creation);
      }
      return allowed ? std::string() : allowed.error().message;
    };
    // A config pending refusing it, or the one in force with none pending: from the config alone, a stop. The one in
    // force refusing what a config pending takes (the programs switched on, say): it waits for that one.
    for (size_t i = configs.size(); i-- > 0;) {
      const std::string fault = faultUnder(configs[i]);
      if (fault.empty()) {
        continue;
      }
      if (i == 0 && configs.size() > 1) {
        out.waits = what + " waits for the config pending: the one in force refuses it (" + fault + ")";
      } else {
        out.stop = what + ": the chain would refuse it: " + fault;
      }
      return out;
    }
    auto built = buildCreate(rules.value(), genesisHash_, signer_, make.spec, nowS);
    if (!built) {
      return RoeErrorBase(what + ": " + built.error().message);
    }
    const uint64_t costs = make.spec.amount + built.value().second;
    if (nativeOf(ledgerAccount.value()) < costs) {
      out.waits = account + " holds " + std::to_string(nativeOf(ledgerAccount.value())) + "; making " + what +
                  " takes " + std::to_string(costs) + " (its rent ahead, stake and fee): top it up";
      return out;
    }
    if (step.id == terms_.bond && !plan.followed) {
      // The final block, never the tip: the follower reads on from it, and the bond can only be in a later one.
      auto blocks = chain_.blocks(status.value().finalized, 1);
      if (!blocks) {
        return blocks.error();
      }
      if (blocks.value().empty()) {
        out.waits = "block " + std::to_string(status.value().finalized) + " is not read yet";
        return out;
      }
      out.followFrom = ReadAt{status.value().finalized, blocks.value().front().hash};
    }
    out.built = BuiltSetup{step.id, std::move(built.value().first)};
    out.waits = "making " + what;
  }
  out.done = done == steps.size();
  if (out.done) {
    out.waits.clear();
  }
  return out;
}

Roe<std::vector<engine::RecordEffect>> Setup::apply(engine::Bank& bank, const SetupRead& read) {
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
  if (read.followFrom && !bank.book().followed()) {
    if (auto followed = bank.followed(read.followFrom->height, read.followFrom->hash, {}); !followed) {
      return RoeErrorBase("the follower's start: " + followed.error().message);
    }
  }
  if (read.built) {
    auto journaled = bank.recordBuilt(RecordKind::Setup, engine::objectOf(read.built->account),
                                      read.built->record.bytes, read.built->record.untilSec);
    if (!journaled) {
      return RoeErrorBase("account " + std::to_string(read.built->account) + ": " + journaled.error().message);
    }
  }
  std::vector<engine::RecordEffect> toSend;
  for (const auto& [id, record] : bank.book().pendingRecords()) {
    if (record.kind == RecordKind::Setup) {
      toSend.push_back(record);
    }
  }
  return toSend;
}

std::vector<SendResult> Setup::send(const std::vector<engine::RecordEffect>& records) {
  std::vector<SendResult> out;
  for (const engine::RecordEffect& record : records) {
    out.push_back(chain_.send(record.bytes));
  }
  return out;
}

} // namespace pp::bank::chain
