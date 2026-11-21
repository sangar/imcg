#pragma once

#include "mc/core/arena.h"
#include "mc/core/error.h"
#include "mc/text/str.h"

// recipient_is_handle is true for a phone number or email address, false for a
// chat name such as "Hiking".
bool recipient_is_handle(String to);

// Service is the account a text to a handle goes through; auto is iMessage.
typedef enum Service { SERVICE_AUTO, SERVICE_IMESSAGE, SERVICE_SMS } Service;

// Content says whether what is sent is a text or the path of a file.
typedef enum Content { CONTENT_TEXT, CONTENT_FILE } Content;

// message_send sends a text or file to one handle, a phone number or email
// address, over service, by running /usr/bin/osascript. Both reach the script
// as arguments, never as script text. A missing file is ERR_NOT_FOUND. A
// refused Automation permission gives ERR_PLATFORM with a hint.
[[nodiscard]] Error message_send(Arena *arena, String to, Service service, Content kind, String content, Err *err);

// message_send_to_chat sends a text or file to the chat with guid, from chat.db.
[[nodiscard]] Error message_send_to_chat(Arena *arena, String chat_guid, Content kind, String content, Err *err);
