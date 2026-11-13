#include "watch_cmd.h"

enum { MESSAGES_PER_READ = 100 };

Error message_watch_open(ChatDb *db, MessageWatch *watch, Err *err)
{
    *watch = (MessageWatch){ .db = db };
    return chatdb_last_message_id(db, &watch->last_id, err);
}

Error message_watch_next(MessageWatch *watch, Arena *arena, Message **messages, size_t *count, Err *err)
{
    Error error = chatdb_messages_after(watch->db, arena, watch->last_id, MESSAGES_PER_READ, messages, count, err);
    if (error == ERR_OK && *count > 0) {
        watch->last_id = (*messages)[*count - 1].id;
    }
    return error;
}
