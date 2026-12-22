#include "bank/engine/Standby.h"

#include "bank/engine/Effects.h"

namespace pp::bank::engine {

ResultOrError<std::unique_ptr<Standby>, RoeErrorBase> Standby::open(Book book, std::unique_ptr<Journal> journal) {
  if (!journal) {
    return RoeErrorBase("standby: no journal");
  }
  if (auto replayed = journal->replay(book); !replayed) {
    return replayed.error();
  }
  return std::unique_ptr<Standby>(new Standby(std::move(book), std::move(journal)));
}

ResultOrError<void, RoeErrorBase> Standby::take(uint64_t position, const std::string& record) {
  auto effect = decodeEffect(record);
  if (!effect) {
    return effect.error();
  }
  if (auto written = journal_->appendRecord(position, record); !written) {
    return written.error();
  }
  book_.apply(effect.value());
  return {};
}

ResultOrError<std::unique_ptr<Bank>, RoeErrorBase> Standby::takeOver(std::unique_ptr<Standby> standby,
                                                                     BankConfig config, Book fresh) {
  if (!standby) {
    return RoeErrorBase("standby: none");
  }
  // The bank rebuilds its book from the journal, as at any start: one path for every state.
  return Bank::open(std::move(config), std::move(fresh), std::move(standby->journal_));
}

} // namespace pp::bank::engine
