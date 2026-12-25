#ifndef PP_BANK_CHAIN_REFUSAL_WATCH_H
#define PP_BANK_CHAIN_REFUSAL_WATCH_H

#include "bank/chain/ChainView.h"
#include "bank/chain/Records.h"

#include "bank/engine/Book.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace pp::bank::chain {

/** A record built again after the chain refused it by name to its window's end, while the bank's check passes it. */
struct Disputed {
  /** The record built again. */
  uint64_t id{0};
  /** What the operator reads: the record and the node's last reason. */
  std::string why;
  /** The second window in a row: its piece stops (the answers and the rent: an alarm still). */
  bool second{false};

  bool operator==(const Disputed&) const = default;
};

/**
 * One piece's refusals, as the bank weighs them (projects/ledger DESIGN § 2, "A refusal is a node's word; the stop is
 * the bank's"). A send's answer naming the record itself (`SendResult::named`) is kept as that record's last answer;
 * any other answer, or the record settled, drops it. A record settled dead with one waits for the piece's next build:
 * the step that settles it and the next that applies, as a piece builds again at most a step after a death. Built
 * again then, under the same id, the bank's check passed it: a disagreement, an alarm until that record settles; a
 * second in a row is a stop. Not built, the piece's own check judged, and it ends. Memory only: a restart starts afresh.
 *
 * "Built again" is by the record's subject: its id, the same when a piece builds a record for the same thing; a rent
 * top-up names its account's proven slot, so its subject is its account.
 *
 * Why a step after a death is enough: every piece plans from the book before its read, and a record pending in the
 * plan is never built beside; its death is journaled in the step's apply, after the read. So the next step's plan has
 * it dead and that step's read builds the next one, or the piece's own check refuses it there. The anchor, the payouts
 * (both kinds), the rent and the setup are tested so; the returns and the close plan and settle the same way.
 *
 * A node's reason is outside text: kept as one line of at most `REASON_BYTES` bytes, cut between characters
 * (pp-cpp-common's LogOutsideText).
 */
class RefusalWatch {
public:
  /** The most of a node's reason kept, for `/status` and the log. */
  static constexpr size_t REASON_BYTES = 200;
  /** What a record is for, the same across its rebuilds. */
  using Subject = std::function<uint64_t(const engine::RecordEffect&)>;
  /** By the record's id. */
  RefusalWatch();
  explicit RefusalWatch(Subject subject);

  /** The answers to the records sent this step, `results[i]` to `records[i]`. */
  void sent(const std::vector<engine::RecordEffect>& records, const std::vector<SendResult>& results);
  /** The settles applied this step, before the records it built are looked at. */
  void settled(const std::vector<Settle>& settles);
  /** Of `records`, to be sent, those built again from a record that died refused by name: each once. */
  std::vector<Disputed> rebuilt(const std::vector<engine::RecordEffect>& records);
  /** The end of a step that applied: a record not built again by its second step ends its wait. */
  void stepped();
  /** The disagreements standing, each until its record settles: what `/status` shows. */
  std::vector<std::string> alarms() const;

private:
  Subject subject_;
  struct Named {
    uint64_t subject{0};
    std::string reason;
  };
  /** The last answer of each record pending (by id), when it named the record. */
  std::map<uint64_t, Named> named_;
  /** The subject of each record sent, until it settles. */
  std::map<uint64_t, uint64_t> subjects_;
  struct Waiting {
    std::string reason;
    int steps{0};
  };
  /** Subjects whose record settled dead with a named last answer, waiting for the piece's next build. */
  std::map<uint64_t, Waiting> waiting_;
  /** Subjects built again after one disagreement, and its text, until their record settles. */
  std::map<uint64_t, std::string> disputed_;
};

} // namespace pp::bank::chain

#endif
