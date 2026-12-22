#include "bank/engine/Journal.h"

#include "bank/engine/Effects.h"

#include <sqlite3.h>

namespace pp::bank::engine {

namespace {

RoeErrorBase failed(sqlite3* db, std::string_view what) {
  return RoeErrorBase("journal: " + std::string(what) + ": " + (db ? sqlite3_errmsg(db) : "no database"));
}

/** One prepared statement, finalized when it goes. */
class Statement {
public:
  Statement(sqlite3* db, const char* sql) { ok_ = sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr) == SQLITE_OK; }
  ~Statement() { sqlite3_finalize(stmt_); }
  Statement(const Statement&) = delete;
  Statement& operator=(const Statement&) = delete;

  bool ok() const { return ok_; }
  sqlite3_stmt* get() { return stmt_; }
  void bind(int index, uint64_t value) { sqlite3_bind_int64(stmt_, index, static_cast<sqlite3_int64>(value)); }
  void bind(int index, const std::string& bytes) {
    sqlite3_bind_blob(stmt_, index, bytes.data(), static_cast<int>(bytes.size()), SQLITE_TRANSIENT);
  }
  int step() { return sqlite3_step(stmt_); }
  uint64_t u64(int column) { return static_cast<uint64_t>(sqlite3_column_int64(stmt_, column)); }
  std::string bytes(int column) {
    const auto* data = static_cast<const char*>(sqlite3_column_blob(stmt_, column));
    return data ? std::string(data, static_cast<size_t>(sqlite3_column_bytes(stmt_, column))) : std::string();
  }

private:
  sqlite3_stmt* stmt_{nullptr};
  bool ok_{false};
};

bool exec(sqlite3* db, const char* sql) {
  return sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
}

} // namespace

ResultOrError<std::unique_ptr<Journal>, RoeErrorBase> Journal::open(const std::string& path) {
  sqlite3* db = nullptr;
  if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr) !=
      SQLITE_OK) {
    auto error = failed(db, "open");
    sqlite3_close(db);
    return error;
  }
  std::unique_ptr<Journal> journal(new Journal(db));
  // Each record durable before its answer: WAL with a full sync at every commit.
  if (!exec(db, "PRAGMA journal_mode=WAL;") || !exec(db, "PRAGMA synchronous=FULL;") ||
      !exec(db,
            "CREATE TABLE IF NOT EXISTS log (n INTEGER PRIMARY KEY, record BLOB NOT NULL);"
            "CREATE TABLE IF NOT EXISTS entries (seq INTEGER PRIMARY KEY, n INTEGER NOT NULL);")) {
    return failed(db, "schema");
  }
  Statement last(db, "SELECT COALESCE(MAX(n), 0) FROM log;");
  if (!last.ok() || last.step() != SQLITE_ROW) {
    return failed(db, "last");
  }
  journal->last_ = last.u64(0);
  return journal;
}

Journal::~Journal() {
  sqlite3_close(db_);
}

ResultOrError<uint64_t, RoeErrorBase> Journal::write(const std::string& record, std::optional<uint64_t> seq) {
  if (!exec(db_, "BEGIN IMMEDIATE;")) {
    return failed(db_, "begin");
  }
  const uint64_t position = last_ + 1;
  Statement log(db_, "INSERT INTO log (n, record) VALUES (?1, ?2);");
  bool ok = log.ok();
  if (ok) {
    log.bind(1, position);
    log.bind(2, record);
    ok = log.step() == SQLITE_DONE;
  }
  if (ok && seq) {
    Statement entry(db_, "INSERT INTO entries (seq, n) VALUES (?1, ?2);");
    ok = entry.ok();
    if (ok) {
      entry.bind(1, *seq);
      entry.bind(2, position);
      ok = entry.step() == SQLITE_DONE;
    }
  }
  if (!ok || !exec(db_, "COMMIT;")) {
    auto error = failed(db_, "append");
    exec(db_, "ROLLBACK;");
    return error;
  }
  last_ = position;
  return position;
}

ResultOrError<uint64_t, RoeErrorBase> Journal::append(const Effect& effect) {
  const auto* entry = std::get_if<EntryEffect>(&effect);
  return write(encodeEffect(effect), entry ? std::optional<uint64_t>(entry->entry.seq) : std::nullopt);
}

ResultOrError<uint64_t, RoeErrorBase> Journal::appendRecord(uint64_t position, const std::string& record) {
  if (position != last_ + 1) {
    return RoeErrorBase("journal: record " + std::to_string(position) + " is not the next");
  }
  auto effect = decodeEffect(record);
  if (!effect) {
    return effect.error();
  }
  const auto* entry = std::get_if<EntryEffect>(&effect.value());
  return write(record, entry ? std::optional<uint64_t>(entry->entry.seq) : std::nullopt);
}

ResultOrError<std::vector<std::pair<uint64_t, std::string>>, RoeErrorBase> Journal::after(uint64_t position,
                                                                                          size_t limit) const {
  Statement read(db_, "SELECT n, record FROM log WHERE n > ?1 ORDER BY n LIMIT ?2;");
  if (!read.ok()) {
    return failed(db_, "read");
  }
  read.bind(1, position);
  read.bind(2, static_cast<uint64_t>(limit));
  std::vector<std::pair<uint64_t, std::string>> out;
  int step = SQLITE_ROW;
  while ((step = read.step()) == SQLITE_ROW) {
    out.emplace_back(read.u64(0), read.bytes(1));
  }
  if (step != SQLITE_DONE) {
    return failed(db_, "read");
  }
  return out;
}

ResultOrError<std::optional<EntryEffect>, RoeErrorBase> Journal::entry(uint64_t seq) const {
  Statement read(db_, "SELECT log.record FROM entries JOIN log ON log.n = entries.n WHERE entries.seq = ?1;");
  if (!read.ok()) {
    return failed(db_, "entry");
  }
  read.bind(1, seq);
  const int step = read.step();
  if (step == SQLITE_DONE) {
    return std::optional<EntryEffect>();
  }
  if (step != SQLITE_ROW) {
    return failed(db_, "entry");
  }
  auto effect = decodeEffect(read.bytes(0));
  if (!effect || !std::holds_alternative<EntryEffect>(effect.value())) {
    return RoeErrorBase("journal: entry " + std::to_string(seq) + " does not decode");
  }
  return std::optional<EntryEffect>(std::get<EntryEffect>(std::move(effect.value())));
}

ResultOrError<void, RoeErrorBase> Journal::replay(Book& book) const {
  constexpr size_t BATCH = 1000;
  uint64_t at = 0;
  while (true) {
    auto records = after(at, BATCH);
    if (!records) {
      return records.error();
    }
    for (const auto& [position, record] : records.value()) {
      auto effect = decodeEffect(record);
      if (!effect) {
        return RoeErrorBase("journal: record " + std::to_string(position) + ": " + effect.error().message);
      }
      book.apply(effect.value());
      at = position;
    }
    if (records->size() < BATCH) {
      return {};
    }
  }
}

} // namespace pp::bank::engine
