#pragma once

#include "mc/core/arena.h"
#include "mc/core/error.h"
#include "mc/text/str.h"

// message_send sends text to one handle, a phone number or email address, over
// iMessage, by running /usr/bin/osascript. Both reach the script as arguments,
// never as script text. A refused Automation permission gives ERR_PLATFORM with
// a hint.
[[nodiscard]] Error message_send(Arena *arena, String to, String text, Err *err);
