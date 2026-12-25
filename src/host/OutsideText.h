#pragma once

#include "common/LogText.h"

#include <cstddef>
#include <string>
#include <string_view>

namespace pp::bank::host {

/** The most of a text that may carry a node's words the bank shows: its own words around a node's reason. */
inline constexpr size_t OUTSIDE_TEXT_BYTES = 1024;

/**
 * Text built from what the chain or a node holds (a stop, a refusal, a read's error, a wait, an alarm), as /status
 * shows it and a log line writes it: one line of valid UTF-8, never longer than OUTSIDE_TEXT_BYTES.
 */
inline std::string outsideText(std::string_view text) {
  return logging::LogOutsideText(text, OUTSIDE_TEXT_BYTES);
}

} // namespace pp::bank::host
