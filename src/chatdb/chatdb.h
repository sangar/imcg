#pragma once

#include <stdint.h>

#include "mc/core/arena.h"
#include "mc/core/error.h"
#include "mc/text/str.h"

// ChatDb is Messages' chat.db, opened read-only while Messages.app writes to it.
typedef struct ChatDb ChatDb;

// CHATDB_ALL as a limit lists every chat.
static const size_t CHATDB_ALL = SIZE_MAX;

// Chat is one conversation. A chat without a display name, such as a 1:1
// chat, has its identifier as name and named false; Messages names it after
// its participants' handles instead. ids are the chat.db chats it is made of:
// its own id, and more once contacts_merge_chats joins a person's chats.
// unread_count is its received messages you have not read, as Messages counts
// them, leaving out tapbacks and system messages. identifier, service and the
// account fields are chat.db's, empty where it has none.
typedef struct Chat {
    int64_t id;
    String name;
    bool named;
    StringList participants;
    String guid;
    String identifier;
    String service;
    String account_id;
    String account_login;
    String last_addressed_handle;
    int64_t *ids;
    size_t id_count;
    int64_t last_message_ms;
    size_t unread_count;
} Chat;

// chat_is_group is true for a group chat, whose identifier or guid has ";+;".
bool chat_is_group(const Chat *chat);

// Reaction is one tapback on a message: emoji is ❤️, 👍, 👎, 😂, ‼️, ❓ or the
// emoji picked, and type its name: love, like, dislike, laugh, emphasis,
// question or custom. sender is the handle it came from, yours when from_me;
// sender_name is left for the caller.
typedef struct Reaction {
    int64_t id;
    String emoji;
    String type;
    bool from_me;
    String sender;
    String sender_name;
    int64_t sent_ms;
} Reaction;

// Attachment is one file of a message: path is its full path, missing whether
// no file is there now.
typedef struct Attachment {
    String path;
    String filename;
    String transfer_name;
    String uti;
    String mime_type;
    int64_t total_bytes;
    bool is_sticker;
    bool missing;
} Attachment;

// SystemEvent is what a system message, such as "You started sharing location",
// tells instead of text.
typedef enum SystemEvent {
    EVENT_NONE,
    EVENT_LOCATION_STARTED,
    EVENT_LOCATION_STOPPED,
    EVENT_MEMBER_ADDED,
    EVENT_MEMBER_REMOVED,
    EVENT_GROUP_RENAMED,
    EVENT_GROUP_LEFT,
    EVENT_GROUP_PHOTO_CHANGED,
    EVENT_GROUP_PHOTO_REMOVED,
    EVENT_AUDIO_KEPT,
    EVENT_FACETIME,
} SystemEvent;

// Message is one message. sender is empty when from_me, and sender_name is
// left for the caller to fill in. text is empty for a message with no text,
// such as a lone attachment or an unsent one. attachments are its files under
// ~/Library/Messages/Attachments. reactions are the tapbacks it has now. read
// is whether you have read it or, for one of yours, whether the recipient has,
// which needs their read receipts. Times are Unix milliseconds, 0 for none.
// destination_caller_id is which of your handles Messages used. event is set when the row is a system message instead: member
// is who was added or removed, with member_name left for the caller, and
// group_title is the group's new name.
//
// When reaction is set, the row is a tapback instead, as `watch` reports it:
// reaction_type is its name, text the tapback row's own, such as "Liked “Hi”",
// reacted_to_text and reacted_to_guid the text and guid of the message reacted
// to, and removed means the tapback was taken back.
typedef struct Message {
    int64_t id;
    int64_t chat_id;
    String guid;
    String thread_originator_guid;
    String destination_caller_id;
    int64_t sent_ms;
    bool from_me;
    String sender;
    String sender_name;
    String text;
    Attachment *attachments;
    size_t attachment_count;
    int64_t edited_ms;
    int64_t unsent_ms;
    bool read;
    int64_t read_ms;
    SystemEvent event;
    String member;
    String member_name;
    String group_title;
    Reaction *reactions;
    size_t reaction_count;
    String reaction;
    String reaction_type;
    String reacted_to_guid;
    String reacted_to_text;
    bool removed;
} Message;

bool chat_ids_contain(const int64_t *ids, size_t count, int64_t id);

// MessageFilter keeps the messages sent from start_ms until end_ms, 0 for no
// bound, by one of senders, or anyone when there are none. A sender is a
// handle, compared ignoring case; yours is the handle you sent from, as imsg
// compares them.
typedef struct MessageFilter {
    int64_t start_ms;
    int64_t end_ms;
    StringList senders;
} MessageFilter;

// chatdb_default_path is ~/Library/Messages/chat.db, in arena.
String chatdb_default_path(Arena *arena);

// chatdb_open opens path read-only. Failing to read it gives ERR_PLATFORM with
// the Full Disk Access hint, since that is the usual reason.
[[nodiscard]] Error chatdb_open(Arena *arena, String path, ChatDb **db, Err *err);
void chatdb_close(ChatDb *db);
// chatdb_interrupt makes the read that db is in the middle of fail soon. Any
// thread may call it, until chatdb_close.
void chatdb_interrupt(ChatDb *db);

// chatdb_chats lists up to limit chats with messages, latest first, in arena.
[[nodiscard]] Error chatdb_chats(ChatDb *db, Arena *arena, size_t limit, Chat **chats, size_t *count, Err *err);


// chatdb_history lists the latest limit messages filter keeps of the chats
// with chat_ids, oldest first, in arena.
[[nodiscard]] Error chatdb_history(ChatDb *db, Arena *arena, const int64_t *chat_ids, size_t id_count, size_t limit,
                                   const MessageFilter *filter, Message **messages, size_t *count, Err *err);

// chatdb_last_message_id is the highest message ROWID, 0 for none.
[[nodiscard]] Error chatdb_last_message_id(ChatDb *db, int64_t *id, Err *err);

// chatdb_messages_between lists the messages and tapbacks filter keeps with an
// id above after_id up to through_id, in every chat, oldest first, in arena.
[[nodiscard]] Error chatdb_messages_between(ChatDb *db, Arena *arena, int64_t after_id, int64_t through_id,
                                            const MessageFilter *filter, Message **messages, size_t *count, Err *err);
