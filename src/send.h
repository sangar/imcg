#pragma once

#include "mc/core/arena.h"
#include "mc/core/error.h"
#include "mc/text/str.h"

// message_send sends text to one handle, a phone number or email address, over
// iMessage, by running /usr/bin/osascript. Both reach the script as arguments,
// never as script text. A refused Automation permission gives ERR_PLATFORM with
// a hint.
// recipient_is_handle is true for a phone number or email address, false for a
// chat name such as "Hiking".
bool recipient_is_handle(String to);

[[nodiscard]] Error message_send(Arena *arena, String to, String text, Err *err);

// message_send_to_chat sends text to the chat with guid, from chat.db.
[[nodiscard]] Error message_send_to_chat(Arena *arena, String chat_guid, String text, Err *err);
