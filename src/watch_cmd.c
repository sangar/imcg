#include "watch_cmd.h"

enum { MESSAGES_PER_READ = 100 };

Error message_watch_open(ChatDb *db, int64_t chat_id, MessageWatch *watch, Err *err)
{
    *watch = (MessageWatch){ .db = db, .chat_id = chat_id };
    return chatdb_last_message_id(db, &watch->last_id, err);
}

Error message_watch_next(MessageWatch *watch, Arena *arena, Message **messages, size_t *count, Err *err)
{
    Error error = chatdb_messages_after(watch->db, arena, watch->last_id, MESSAGES_PER_READ, messages, count, err);
    if (error != ERR_OK || *count == 0) {
        return error;
    }
    watch->last_id = (*messages)[*count - 1].id;
    size_t kept = 0;
    for (size_t i = 0; i < *count; i++) {
        if (watch->chat_id == 0 || (*messages)[i].chat_id == watch->chat_id) {
            (*messages)[kept++] = (*messages)[i];
        }
    }
    *count = kept;
    return ERR_OK;
}
