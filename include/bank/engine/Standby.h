#ifndef PP_BANK_ENGINE_STANDBY_H
#define PP_BANK_ENGINE_STANDBY_H

#include "bank/engine/Bank.h"
#include "bank/engine/Book.h"
#include "bank/engine/Journal.h"

#include "common/ResultOrError.hpp"

#include <memory>
#include <string>

/**
 * A standby (pp-specs programs/bank DESIGN § 8): fed the primary's journal as it is written, record by record and in
 * order, it keeps its own journal and book; told to, it takes over as the bank. The transport that feeds it is the
 * host's.
 */
namespace pp::bank::engine {

class Standby {
public:
  /** A standby over its own `journal` (empty, or what it took before a restart), its book rebuilt from it. */
  static ResultOrError<std::unique_ptr<Standby>, RoeErrorBase> open(Book book, std::unique_ptr<Journal> journal);

  /** The primary's record at `position`: the next one, or refused. */
  ResultOrError<void, RoeErrorBase> take(uint64_t position, const std::string& record);
  /** The position it has taken up to: where the primary's feed resumes. */
  uint64_t last() const { return journal_->last(); }
  const Book& book() const { return book_; }

  /** Becomes the bank, with what it has taken (the standby is spent). */
  static ResultOrError<std::unique_ptr<Bank>, RoeErrorBase> takeOver(std::unique_ptr<Standby> standby,
                                                                     BankConfig config, Book fresh);

private:
  Standby(Book book, std::unique_ptr<Journal> journal) : book_(std::move(book)), journal_(std::move(journal)) {}

  Book book_;
  std::unique_ptr<Journal> journal_;
};

} // namespace pp::bank::engine

#endif
