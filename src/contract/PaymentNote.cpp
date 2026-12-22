#include "bank/contract/PaymentNote.h"

#include "bank/contract/Encoding.h"

#include "common/ValueJson.h"

namespace pp::bank::contract {

namespace {

constexpr size_t HASH_BYTES = 32;

RoeErrorBase refused(std::string message) {
  return RoeErrorBase(std::move(message));
}

} // namespace

std::string PaymentNote::toJson() const {
  common::Object object;
  object.set("series", decimal(series));
  object.set("auth_id", base64Url(authId));
  object.set("credited", decimal(credited));
  object.set("nonce", base64Url(nonce));
  return common::DumpJson(object);
}

ResultOrError<PaymentNote, RoeErrorBase> PaymentNote::fromJson(std::string_view json) {
  auto object = common::ParseObject(std::string(json));
  if (!object) {
    return refused("payment note: not a JSON object");
  }
  const auto series = object->getString("series");
  const auto authId = object->getString("auth_id");
  const auto credited = object->getString("credited");
  const auto nonce = object->getString("nonce");
  if (!series || !authId || !credited || !nonce) {
    return refused("payment note: a field is missing");
  }
  PaymentNote note;
  const auto seriesValue = fromDecimal(*series);
  const auto creditedValue = fromDecimal(*credited);
  const auto authBytes = fromBase64Url(*authId);
  const auto nonceBytes = fromBase64Url(*nonce);
  if (!seriesValue || !creditedValue || !authBytes || authBytes->size() != HASH_BYTES || !nonceBytes ||
      nonceBytes->size() != HASH_BYTES) {
    return refused("payment note: a field is malformed");
  }
  note.series = *seriesValue;
  note.credited = *creditedValue;
  note.authId = *authBytes;
  note.nonce = *nonceBytes;
  return note;
}

std::string PaymentNote::creditId() const {
  return std::string(1, '\x01') + authId;
}

} // namespace pp::bank::contract
