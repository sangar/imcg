#pragma once

#include "chatdb/chatdb.h"

// WATCH_POLL_MS is how often watch looks for new messages. File events cannot
// replace it: FSEvents reports a change when the writer closes the file, and
// Messages.app keeps chat.db-wal open.
enum { WATCH_POLL_MS = 250 };

// MessageWatch follows new messages by reading those above the last one seen.
typedef struct MessageWatch {
    ChatDb *db;
    int64_t chat_id;
    int64_t last_id;
} MessageWatch;

// message_watch_open starts after the newest message already in db and
// follows chat_id, or every chat when it is 0.
[[nodiscard]] Error message_watch_open(ChatDb *db, int64_t chat_id, MessageWatch *watch, Err *err);

// message_watch_next lists the messages that arrived since the last call, in
// arena, oldest first.
[[nodiscard]] Error message_watch_next(MessageWatch *watch, Arena *arena, Message **messages, size_t *count, Err *err);
