#pragma once

#include "chatdb/chatdb.h"
#include "chatdb/contacts.h"

// Loader reads chat.db for the full-screen view on a thread of its own, so
// that a slow read never holds up a key. It lists the chats at once and again
// as messages arrive, with the messages of the chat last asked for.
typedef struct Loader Loader;

typedef enum LoadedKind { LOADED_CHATS, LOADED_MESSAGES, LOADED_FAILURE } LoadedKind;

// Loaded is one thing the loader read. Whoever takes it owns arena, which
// holds all of it, and destroys that. LOADED_CHATS has the chats, latest first
// as contacts_chats gives them, and arrived, the chat.db chat of each message
// received since the last ones. LOADED_MESSAGES has the latest messages of the
// chat with chat_id, oldest first, their people named. LOADED_FAILURE has err;
// the loader goes on, and tries again what it needs.
typedef struct Loaded {
    Arena *arena;
    LoadedKind kind;
    Chat *chats;
    size_t chat_count;
    int64_t *arrived;
    size_t arrived_count;
    int64_t chat_id;
    Message *messages;
    size_t message_count;
    Err err;
} Loaded;

// loader_start starts the thread, which alone uses db until loader_stop.
// ready, called on that thread with context, says something can be taken. db
// and contacts are borrowed.
[[nodiscard]] Error loader_start(ChatDb *db, const Contacts *contacts, void (*ready)(void *context), void *context,
                                 Loader **loader, Err *err);
// loader_open_chat asks for the messages of chat, now and as they arrive,
// instead of those of the chat asked for before.
void loader_open_chat(Loader *loader, const Chat *chat);
// loader_take waits up to timeout_ms for what was read next, or returns nullptr.
Loaded *loader_take(Loader *loader, int64_t timeout_ms);
// loader_stop interrupts a read, waits for the thread and frees the loader.
void loader_stop(Loader *loader);
