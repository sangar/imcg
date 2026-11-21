#pragma once

#include "chatdb/chatdb.h"

// WATCH_POLL_MS is how often watch looks for new messages by default. File
// events cannot replace it: FSEvents reports a change when the writer closes
// the file, and Messages.app keeps chat.db-wal open.
// WATCH_MIN_POLL_MS keeps a short --debounce, such as 0, from spinning.
enum { WATCH_POLL_MS = 250, WATCH_MIN_POLL_MS = 10 };

// MessageWatch follows new messages by reading those above the last one seen.
// behind is whether more messages were waiting after the last read.
typedef struct MessageWatch {
    ChatDb *db;
    const int64_t *chat_ids;
    size_t id_count;
    MessageFilter filter;
    int64_t last_id;
    bool behind;
} MessageWatch;

// message_watch_open starts after the message with since_id or, when it is 0,
// after the newest message already in db. It follows the messages filter keeps
// in the chats with chat_ids, or every chat when id_count is 0.
[[nodiscard]] Error message_watch_open(ChatDb *db, const int64_t *chat_ids, size_t id_count, MessageFilter filter,
                                       int64_t since_id, MessageWatch *watch, Err *err);

// message_watch_next lists the messages that arrived since the last call, in
// arena, oldest first, reading a bounded number at a time.
[[nodiscard]] Error message_watch_next(MessageWatch *watch, Arena *arena, Message **messages, size_t *count, Err *err);
