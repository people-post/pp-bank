#include "bank/chain/RefusalWatch.h"

#include <algorithm>
#include <utility>

namespace pp::bank::chain {

RefusalWatch::RefusalWatch() : RefusalWatch([](const engine::RecordEffect& r) { return r.id; }) {}

RefusalWatch::RefusalWatch(Subject subject) : subject_(std::move(subject)) {}

void RefusalWatch::sent(const std::vector<engine::RecordEffect>& records, const std::vector<SendResult>& results) {
  const size_t n = std::min(records.size(), results.size());
  for (size_t i = 0; i < n; ++i) {
    const uint64_t subject = subject_(records[i]);
    subjects_[records[i].id] = subject;
    if (results[i].sent == Sent::Refused && results[i].named) {
      const std::string& said = results[i].message;
      named_[records[i].id] =
          Named{subject, said.size() > REASON_BYTES ? said.substr(0, REASON_BYTES) + "… (cut)" : said};
    } else {
      named_.erase(records[i].id);
    }
  }
}

void RefusalWatch::settled(const std::vector<Settle>& settles) {
  for (const Settle& s : settles) {
    const auto named = named_.find(s.id);
    if (s.outcome == engine::SettledEffect::Outcome::Dead && named != named_.end()) {
      waiting_[named->second.subject] = Waiting{named->second.reason, 0};
    } else if (const auto subject = subjects_.find(s.id); subject != subjects_.end()) {
      disputed_.erase(subject->second); // in a block, or dead for another reason: the disagreement passed
    }
    if (named != named_.end()) {
      named_.erase(named);
    }
    subjects_.erase(s.id);
  }
}

std::vector<Disputed> RefusalWatch::rebuilt(const std::vector<engine::RecordEffect>& records) {
  std::vector<Disputed> out;
  for (const engine::RecordEffect& r : records) {
    const uint64_t subject = subject_(r);
    const auto it = waiting_.find(subject);
    if (it == waiting_.end()) {
      continue;
    }
    const bool second = disputed_.contains(subject);
    std::string why = "record " + std::to_string(r.id) + " refused by name to its window's end" +
                      (second ? " twice" : "") + " while the bank's check passes it: " + it->second.reason;
    disputed_[subject] = why;
    out.push_back(Disputed{r.id, std::move(why), second});
    waiting_.erase(it);
  }
  return out;
}

void RefusalWatch::stepped() {
  for (auto it = waiting_.begin(); it != waiting_.end();) {
    if (++it->second.steps >= 2) {
      disputed_.erase(it->first); // not built again: the piece's own check judged
      it = waiting_.erase(it);
    } else {
      ++it;
    }
  }
}

std::vector<std::string> RefusalWatch::alarms() const {
  std::vector<std::string> out;
  out.reserve(disputed_.size());
  for (const auto& [subject, why] : disputed_) {
    out.push_back(why);
  }
  return out;
}

} // namespace pp::bank::chain
