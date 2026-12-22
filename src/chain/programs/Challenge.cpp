#include "bank/chain/programs/Challenge.h"

#include "ledger/chain/Types.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/program/Bond.h"
#include "ledger/program/BuiltIn.h"
#include "ledger/program/Series.h"

namespace pp::bank::chain::programs {

namespace challenge = ledger::program::challenge;
namespace bond = ledger::program::bond;
namespace series = ledger::program::series;
using ledger::program::BuiltIn;

namespace {

/** A bond's state, as it stores it: status, open counts, the bad period, and two kept commitments (Bond.cpp). */
constexpr size_t BOND_STATE_BYTES = 1 + 4 + 4 + (1 + 8) + (1 + series::Kept::BYTES) + (1 + series::Kept::BYTES);

} // namespace

CallRecord answerCall(uint64_t challengeId, uint32_t timelyPeriods, const challenge::Answer& answer) {
  CallRecord call;
  call.kind = engine::RecordKind::Answer;
  call.object = engine::objectOf(challengeId);
  call.account = challengeId;
  call.program = BuiltIn::CHALLENGE;
  call.method = challenge::M_ANSWER;
  call.args = answer.encode();
  // Its effects (pp-ledger WIRE_SCHEMA, the challenge): the challenge's state and its deposit out to the caller; the
  // bond told, which writes its state and, for a timely challenge, its ring. Three accounts.
  std::vector<WriteBound> bondWrites{{"state", BOND_STATE_BYTES}};
  if (timelyPeriods > 0) {
    bondWrites.push_back({"timely", bond::Timely::ENTRY_BYTES + size_t{timelyPeriods} * bond::Timely::ENTRY_BYTES});
  }
  call.effectsBytes = effectsBound({{{"state", 1}}, bondWrites, {}});
  call.frames = {{BuiltIn::CHALLENGE, challenge::M_ANSWER}, {BuiltIn::BOND, bond::M_ANSWERED}};
  return call;
}

Roe<challenge::Answer> answerIn(const std::string& record) {
  auto unpacked = ledger::utl::binaryUnpack<ledger::Ledger::Record>(record);
  if (!unpacked) {
    return RoeErrorBase("not a record: " + unpacked.error().message);
  }
  auto typed = unpacked.value().decode();
  if (!typed) {
    return RoeErrorBase("not a record: " + typed.error().message);
  }
  const auto* call = std::get_if<ledger::Ledger::TxProgramCall>(&typed.value());
  if (call == nullptr || call->method != challenge::M_ANSWER) {
    return RoeErrorBase("not an answer call");
  }
  auto answer = challenge::Answer::decode(call->meta);
  if (!answer) {
    return RoeErrorBase("not an answer: " + answer.error().message);
  }
  return std::move(answer).value();
}

} // namespace pp::bank::chain::programs
