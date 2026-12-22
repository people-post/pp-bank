#include "bank/engine/Records.h"

#include "ledger/program/Bytes.h"

namespace pp::bank::engine {

bool knownRecordKind(uint8_t kind) {
  return kind >= static_cast<uint8_t>(RecordKind::Commit) && kind <= static_cast<uint8_t>(RecordKind::Setup);
}

uint64_t recordId(RecordKind kind, std::string_view object) {
  ledger::program::Writer in;
  in.u8(static_cast<uint8_t>(kind)).raw(object);
  const std::string h = ledger::program::taggedHash("pp-bank/record-id/v1", in.take());
  uint64_t id = 0;
  for (size_t i = 0; i < 8; ++i) {
    id = (id << 8) | static_cast<uint8_t>(h[i]);
  }
  return id == 0 ? 1 : id;
}

std::string objectOf(uint64_t value) {
  ledger::program::Writer out;
  out.u64(value);
  return out.take();
}

} // namespace pp::bank::engine
