#include "bank/chain/Binding.h"

namespace pp::bank::chain {

Binding::Binding(ChainView& chain, uint64_t vault) : deposits_(chain, vault) {}

DepositsAsk Binding::plan(const engine::Book& book, int64_t nowMs, size_t limit) {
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
  if (book.overdue(nowMs)) {
    const uint64_t open = book.firstOpen();
    ask.countedFrom = open == 0 ? 0 : book.closedDeposits(open - 1).value_or(0);
    ask.periodStart = book.periods().startOf(open);
  }
  return ask;
}

Roe<DepositsRead> Binding::read(const DepositsAsk& ask) {
  return deposits_.read(ask);
}

Roe<BindingTick> Binding::apply(engine::Bank& bank, const DepositsAsk& ask, const DepositsRead& read, int64_t nowMs) {
  BindingTick out;
  out.stop = read.stop;
  out.everyPiece = read.everyPiece;
  out.pending = read.pending;
  if (!out.stop.empty()) {
    return out;
  }
  if (bank.book().depositsFrom() != ask.from) {
    out.stop = "the book's next deposit is " + std::to_string(bank.book().depositsFrom()) + ", the read was from " +
               std::to_string(ask.from);
    return out;
  }
  for (const VaultDeposit& d : read.final) {
    auto seen = bank.depositSeen(engine::SeenDeposit{d.number, d.sender, d.slot, d.reference, d.left}, nowMs);
    if (!seen) {
      return RoeErrorBase("deposit " + std::to_string(d.number) + ": " + seen.error().message);
    }
    ++out.deposits;
  }
  if (read.due && bank.book().depositsFrom() >= *read.due) {
    auto closed = bank.closePeriod(*read.due, read.slot, nowMs);
    if (!closed) {
      return closed.error();
    }
    out.closed = closed.value().period;
  }
  return out;
}

Roe<BindingTick> Binding::tick(engine::Bank& bank, int64_t nowMs, size_t limit) {
  const DepositsAsk ask = plan(bank.book(), nowMs, limit);
  auto read = deposits_.read(ask);
  if (!read) {
    return read.error();
  }
  return apply(bank, ask, read.value(), nowMs);
}

} // namespace pp::bank::chain
