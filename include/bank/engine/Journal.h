#ifndef PP_BANK_ENGINE_JOURNAL_H
#define PP_BANK_ENGINE_JOURNAL_H

#include "bank/engine/Book.h"

#include "common/ResultOrError.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

struct sqlite3;

/**
 * The journal (projects/engine DESIGN § 2): the log of effects in SQLite, each written durably in one transaction
 * before its answer goes out. Positions count from 1. One writer: the bank's process, or a standby's.
 */
namespace pp::bank::engine {

class Journal {
public:
  /** The journal at `path` (made if missing; `:memory:` for one that lasts the process). */
  static ResultOrError<std::unique_ptr<Journal>, RoeErrorBase> open(const std::string& path);
  ~Journal();
  Journal(const Journal&) = delete;
  Journal& operator=(const Journal&) = delete;

  /** Writes one effect; its position. */
  ResultOrError<uint64_t, RoeErrorBase> append(const Effect& effect);
  /** Writes one record as a primary wrote it (a standby): it must decode, and its position must be the next. */
  ResultOrError<uint64_t, RoeErrorBase> appendRecord(uint64_t position, const std::string& record);
  /** The last position written, 0 for none. */
  uint64_t last() const { return last_; }
  /** The records after `position`, at most `limit`, in order. */
  ResultOrError<std::vector<std::pair<uint64_t, std::string>>, RoeErrorBase> after(uint64_t position,
                                                                                   size_t limit) const;
  /** The entry of journal `seq`, or nothing. */
  ResultOrError<std::optional<EntryEffect>, RoeErrorBase> entry(uint64_t seq) const;
  /** Applies every record, in order, to `book` (a start, or a standby taking over). */
  ResultOrError<void, RoeErrorBase> replay(Book& book) const;

private:
  explicit Journal(sqlite3* db) : db_(db) {}
  ResultOrError<uint64_t, RoeErrorBase> write(const std::string& record, std::optional<uint64_t> seq);

  sqlite3* db_;
  uint64_t last_{0};
};

} // namespace pp::bank::engine

#endif
