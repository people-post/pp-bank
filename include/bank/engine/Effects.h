#ifndef PP_BANK_ENGINE_EFFECTS_H
#define PP_BANK_ENGINE_EFFECTS_H

#include "bank/engine/Book.h"

#include "common/ResultOrError.hpp"

#include <string>
#include <string_view>

/**
 * An effect's bytes, as the journal keeps it and a standby is fed it: the bank's own, never on the wire to customers.
 * pp's binary forms (big-endian integers, `LenBytes`); the first byte names the kind: 1 an account opened, 2 an entry,
 * 3 a record to send, 4 a record settled, 5 a deposit reference, 6 a deposit accounted for, 7 a period closed.
 */
namespace pp::bank::engine {

std::string encodeEffect(const Effect& effect);
/** Exactly one effect's bytes, or why not. */
ResultOrError<Effect, RoeErrorBase> decodeEffect(std::string_view bytes);
/** The entry an effect makes: an entry's own, a deposit's credit; none for the others. */
const EntryEffect* entryIn(const Effect& effect);

} // namespace pp::bank::engine

#endif
