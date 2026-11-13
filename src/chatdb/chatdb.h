#pragma once

#include <stdint.h>

#include "mc/core/arena.h"
#include "mc/core/error.h"
#include "mc/text/str.h"

// ChatDb is Messages' chat.db, opened read-only while Messages.app writes to it.
typedef struct ChatDb ChatDb;

// Chat is one conversation. A chat without a display name, such as a 1:1
// chat, has its identifier as name and named false; Messages names it after
// its participants' handles instead.
typedef struct Chat {
    int64_t id;
    String name;
    bool named;
    StringList participants;
    String guid;
    int64_t last_message_unix;
} Chat;

// Reaction is one tapback on a message: emoji is ❤️, 👍, 👎, 😂, ‼️, ❓ or the
// emoji picked. sender is empty when from_me; sender_name is left for the caller.
typedef struct Reaction {
    String emoji;
    bool from_me;
    String sender;
    String sender_name;
} Reaction;

// Message is one message. sender is empty when from_me, and sender_name is
// left for the caller to fill in. text is empty for a message with no text,
// such as a lone attachment or an unsent one. attachments are the full paths
// of its files under ~/Library/Messages/Attachments. reactions are the tapbacks
// it has now.
//
// When reaction is set, the row is a tapback instead, as `watch` reports it:
// text is the text of the message reacted to, and removed means the tapback
// was taken back.
typedef struct Message {
    int64_t id;
    int64_t chat_id;
    int64_t sent_unix;
    bool from_me;
    String sender;
    String sender_name;
    String text;
    StringList attachments;
    bool edited;
    bool unsent;
    Reaction *reactions;
    size_t reaction_count;
    String reaction;
    bool removed;
} Message;

// chatdb_default_path is ~/Library/Messages/chat.db, in arena.
String chatdb_default_path(Arena *arena);

// chatdb_open opens path read-only. Failing to read it gives ERR_PLATFORM with
// the Full Disk Access hint, since that is the usual reason.
[[nodiscard]] Error chatdb_open(Arena *arena, String path, ChatDb **db, Err *err);
void chatdb_close(ChatDb *db);

// chatdb_chats lists up to limit chats with messages, latest first, in arena.
[[nodiscard]] Error chatdb_chats(ChatDb *db, Arena *arena, size_t limit, Chat **chats, size_t *count, Err *err);

// chatdb_chat_guid finds the chat named name, as Messages shows it, and gives
// its guid in arena. No such chat gives ERR_NOT_FOUND.
[[nodiscard]] Error chatdb_chat_guid(ChatDb *db, Arena *arena, String name, String *guid, Err *err);

// chatdb_history lists the latest limit messages of chat_id, oldest first, in arena.
[[nodiscard]] Error chatdb_history(ChatDb *db, Arena *arena, int64_t chat_id, size_t limit, Message **messages,
                                   size_t *count, Err *err);

// chatdb_last_message_id is the highest message ROWID, 0 for none.
[[nodiscard]] Error chatdb_last_message_id(ChatDb *db, int64_t *id, Err *err);

// chatdb_messages_after lists up to limit messages with an id above after_id,
// in every chat, oldest first, in arena.
[[nodiscard]] Error chatdb_messages_after(ChatDb *db, Arena *arena, int64_t after_id, size_t limit,
                                          Message **messages, size_t *count, Err *err);
