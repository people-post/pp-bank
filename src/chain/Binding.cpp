#include "bank/chain/Binding.h"

namespace pp::bank::chain {

Binding::Binding(ChainView& chain, engine::Bank& bank) : bank_(bank), deposits_(chain, bank.book().config().vault) {}

Roe<BindingTick> Binding::tick(int64_t nowMs, size_t limit) {
  const engine::Book& book = bank_.book();
  DepositsAsk ask;
  ask.from = book.depositsFrom();
  ask.limit = limit;
  if (ask.from > 0) {
    // A held deposit keeps its amount until its return is queued, then what was credited (PG050).
    const engine::DepositEffect* newest = book.deposit(ask.from - 1);
    if (newest != nullptr) {
      const auto& d = newest->deposit;
      ask.newest = HeldDeposit{d.number, d.sender, d.slot, d.reference, newest->credited, d.amount};
    }
  }
  const uint64_t open = book.firstOpen();
  if (book.overdue(nowMs)) {
    ask.countedFrom = open == 0 ? 0 : book.closedDeposits(open - 1).value_or(0);
    ask.periodStart = book.periods().startOf(open);
  }
  auto read = deposits_.read(ask);
  if (!read) {
    return read.error();
  }
  BindingTick out;
  out.stop = read.value().stop;
  out.pending = read.value().pending;
  if (!out.stop.empty()) {
    return out;
  }
  for (const VaultDeposit& d : read.value().final) {
    auto seen = bank_.depositSeen(engine::SeenDeposit{d.number, d.sender, d.slot, d.reference, d.left}, nowMs);
    if (!seen) {
      return RoeErrorBase("deposit " + std::to_string(d.number) + ": " + seen.error().message);
    }
    ++out.deposits;
  }
  if (read.value().due && book.depositsFrom() >= *read.value().due) {
    auto closed = bank_.closePeriod(*read.value().due, read.value().slot, nowMs);
    if (!closed) {
      return closed.error();
    }
    out.closed = closed.value().period;
  }
  return out;
}

} // namespace pp::bank::chain
