#pragma once

#include "mc/core/arena.h"
#include "mc/text/str.h"

#include "chatdb.h"

// Contacts maps phone numbers and email addresses to names from the Contacts
// app's databases, read-only. Reading them needs Full Disk Access, as chat.db does.
typedef struct Contacts Contacts;

// contacts_default_dir is ~/Library/Application Support/AddressBook, in arena.
String contacts_default_dir(Arena *arena);

// contacts_load reads every address book under directory. Missing or unreadable
// ones are skipped, so the result may be empty; an empty directory reads none.
Contacts *contacts_load(Arena *arena, String directory);

// contacts_name is the name the accounts with the most weight give handle, an
// account weighing its number of cards, halved for each month since it last
// changed; the first read wins a tie. Empty when no card has handle.
String contacts_name(const Contacts *contacts, Arena *arena, String handle);

// contacts_chat_name is the chat's display name or, for a chat without one, its
// participants' contact names, or handles, joined with ", ", as Messages shows it.
String contacts_chat_name(const Contacts *contacts, Arena *arena, const Chat *chat);

// contacts_name_people fills in the sender names of message and its tapbacks.
void contacts_name_people(const Contacts *contacts, Arena *arena, Message *message);

// contacts_merge_chats joins 1:1 chats with the same person, such as their
// number over iMessage and SMS and their email, into the newest of them, as
// Messages shows them. chats are newest first; named and group chats stay apart.
void contacts_merge_chats(const Contacts *contacts, Arena *arena, Chat *chats, size_t *count);

// contacts_chat_with_id is the chat among chats made of chat.db chat id, or nullptr.
const Chat *contacts_chat_with_id(const Chat *chats, size_t count, int64_t id);

// contacts_chat_named is the chat among chats named name, as Messages shows
// it, or nullptr.
const Chat *contacts_chat_named(const Chat *chats, size_t count, String name);

// contacts_chats lists up to limit chats, latest first, as Messages shows them:
// a person's chats merged and every chat named.
[[nodiscard]] Error contacts_chats(ChatDb *db, const Contacts *contacts, Arena *arena, size_t limit, Chat **chats,
                                   size_t *count, Err *err);
