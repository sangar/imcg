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
// ones are skipped, so the result may be empty.
Contacts *contacts_load(Arena *arena, String directory);

// contacts_name is the name most cards with handle give it, the first read on a
// tie, or empty when no card has it.
String contacts_name(const Contacts *contacts, Arena *arena, String handle);

// contacts_chat_name is the chat's display name or, for a chat without one, its
// participants' contact names, or handles, joined with ", ", as Messages shows it.
String contacts_chat_name(const Contacts *contacts, Arena *arena, const Chat *chat);

// contacts_name_people fills in the sender names of message and its tapbacks.
void contacts_name_people(const Contacts *contacts, Arena *arena, Message *message);
