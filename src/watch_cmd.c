#include "watch_cmd.h"

enum { MESSAGES_PER_READ = 500 };

Error message_watch_open(ChatDb *db, const int64_t *chat_ids, size_t id_count, MessageFilter filter, int64_t since_id,
                         MessageWatch *watch, Err *err)
{
    *watch = (MessageWatch){ .db = db, .chat_ids = chat_ids, .id_count = id_count, .filter = filter, .last_id = since_id };
    return since_id != 0 ? ERR_OK : chatdb_last_message_id(db, &watch->last_id, err);
}

// The read stops at the newest id seen first, so rows the filter leaves out
// still move last_id, and rows written meanwhile wait for the next read.
Error message_watch_next(MessageWatch *watch, Arena *arena, Message **messages, size_t *count, Err *err)
{
    int64_t newest;
    Error error = chatdb_last_message_id(watch->db, &newest, err);
    if (error != ERR_OK) {
        return error;
    }
    int64_t through = newest - watch->last_id > MESSAGES_PER_READ ? watch->last_id + MESSAGES_PER_READ : newest;
    *count = 0;
    if (through > watch->last_id) {
        error = chatdb_messages_between(watch->db, arena, watch->last_id, through, &watch->filter, messages, count, err);
    }
    if (error != ERR_OK) {
        return error;
    }
    watch->last_id = through > watch->last_id ? through : watch->last_id;
    watch->behind = through < newest;
    size_t kept = 0;
    for (size_t i = 0; i < *count; i++) {
        if (watch->id_count == 0 || chat_ids_contain(watch->chat_ids, watch->id_count, (*messages)[i].chat_id)) {
            (*messages)[kept++] = (*messages)[i];
        }
    }
    *count = kept;
    return ERR_OK;
}
