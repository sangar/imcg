#include "contacts.h"

#include <sqlite3.h>
#include <stdio.h>

#include "mc/container/strmap.h"
#include "mc/platform/platform.h"
#include "mc/text/unicode.h"

// NameVotes are the names the cards holding one handle give it, and how many
// cards give each. The same person often has a card in several accounts.
typedef struct NameVotes {
    String *names;
    size_t *counts;
    size_t count;
    size_t capacity;
} NameVotes;

struct Contacts {
    StrMap *votes;
};

static const char ADDRESS_BOOK_FILE[] = "AddressBook-v22.abcddb";

// The record's name, or its organization for a company card, for each phone and email.
static const char CONTACT_HANDLES_SQL[] =
    "SELECT COALESCE(NULLIF(TRIM(COALESCE(r.ZFIRSTNAME, '') || ' ' || COALESCE(r.ZLASTNAME, '')), ''),"
    " r.ZORGANIZATION), p.ZFULLNUMBER"
    " FROM ZABCDPHONENUMBER p JOIN ZABCDRECORD r ON r.Z_PK = p.ZOWNER"
    " UNION ALL"
    " SELECT COALESCE(NULLIF(TRIM(COALESCE(r.ZFIRSTNAME, '') || ' ' || COALESCE(r.ZLASTNAME, '')), ''),"
    " r.ZORGANIZATION), e.ZADDRESS"
    " FROM ZABCDEMAILADDRESS e JOIN ZABCDRECORD r ON r.Z_PK = e.ZOWNER";

// Contacts often store a number without its country code ("912 34 567") while
// Messages always has it ("+4791234567"), so numbers match on their last digits.
enum { PHONE_MATCH_DIGITS = 8 };

static String handle_key(Arena *arena, String handle)
{
    if (str_contains(handle, S("@"))) {
        return unicode_lower(arena, str_trim(handle));
    }
    char *digits = arena_push(arena, handle.len + 1);
    size_t n = 0;
    for (size_t i = 0; i < handle.len; i++) {
        if (handle.data[i] >= '0' && handle.data[i] <= '9') {
            digits[n++] = handle.data[i];
        }
    }
    size_t start = n > PHONE_MATCH_DIGITS ? n - PHONE_MATCH_DIGITS : 0;
    return (String){ digits + start, n - start };
}

static String column_string(Arena *arena, sqlite3_stmt *statement, int column)
{
    const char *data = (const char *)sqlite3_column_text(statement, column);
    return data == NULL ? (String){ 0 } : str_copy(arena, (String){ data, (size_t)sqlite3_column_bytes(statement, column) });
}

static void vote(Contacts *contacts, Arena *arena, String key, String name)
{
    NameVotes *votes = strmap_get(contacts->votes, key);
    if (votes == NULL) {
        votes = arena_push(arena, sizeof *votes);
        *votes = (NameVotes){ 0 };
        strmap_put(contacts->votes, key, votes);
    }
    for (size_t i = 0; i < votes->count; i++) {
        if (str_equal(votes->names[i], name)) {
            votes->counts[i]++;
            return;
        }
    }
    size_t capacity = votes->capacity;
    votes->names = arena_grow(arena, votes->names, &capacity, votes->count, sizeof *votes->names);
    votes->counts = arena_grow(arena, votes->counts, &votes->capacity, votes->count, sizeof *votes->counts);
    votes->names[votes->count] = name;
    votes->counts[votes->count++] = 1;
}

// add_address_book adds the handles of one database. One that cannot be read
// adds nothing: names are a nicety, and handles are shown instead.
static void add_address_book(Contacts *contacts, Arena *arena, String path)
{
    sqlite3 *db;
    if (sqlite3_open_v2(str_cstr(arena, path), &db, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK) {
        sqlite3_close(db);
        return;
    }
    sqlite3_stmt *statement;
    if (sqlite3_prepare_v2(db, CONTACT_HANDLES_SQL, sizeof CONTACT_HANDLES_SQL, &statement, NULL) == SQLITE_OK) {
        while (sqlite3_step(statement) == SQLITE_ROW) {
            String name = column_string(arena, statement, 0);
            String key = handle_key(arena, column_string(arena, statement, 1));
            if (name.len > 0 && key.len > 0) {
                vote(contacts, arena, key, name);
            }
        }
    }
    sqlite3_finalize(statement);
    sqlite3_close(db);
}

static String join_path(Arena *arena, String directory, String name)
{
    return str_format(arena, "%.*s/%.*s", (int)directory.len, directory.data, (int)name.len, name.data);
}

String contacts_default_dir(Arena *arena)
{
    String home = env_home(arena);
    return str_format(arena, "%.*s/Library/Application Support/AddressBook", (int)home.len, home.data);
}

Contacts *contacts_load(Arena *arena, String directory)
{
    Contacts *contacts = arena_push(arena, sizeof *contacts);
    contacts->votes = strmap_create(arena, 256);
    add_address_book(contacts, arena, join_path(arena, directory, S(ADDRESS_BOOK_FILE)));
    String sources = join_path(arena, directory, S("Sources"));
    StringList accounts = { 0 };
    if (dir_list(arena, sources, &accounts, nullptr) == ERR_OK) {
        for (size_t i = 0; i < accounts.count; i++) {
            String account = join_path(arena, sources, accounts.items[i]);
            add_address_book(contacts, arena, join_path(arena, account, S(ADDRESS_BOOK_FILE)));
        }
    }
    return contacts;
}

String contacts_name(const Contacts *contacts, Arena *arena, String handle)
{
    const NameVotes *votes = strmap_get(contacts->votes, handle_key(arena, handle));
    if (votes == NULL) {
        return (String){ 0 };
    }
    size_t best = 0;
    for (size_t i = 1; i < votes->count; i++) {
        if (votes->counts[i] > votes->counts[best]) {
            best = i;
        }
    }
    return votes->names[best];
}

String contacts_chat_name(const Contacts *contacts, Arena *arena, const Chat *chat)
{
    if (chat->named || chat->participants.count == 0) {
        return chat->name;
    }
    StringBuilder names = str_builder_create(arena, 64);
    for (size_t i = 0; i < chat->participants.count; i++) {
        String handle = chat->participants.items[i];
        String name = contacts_name(contacts, arena, handle);
        str_builder_append(&names, i == 0 ? S("") : S(", "));
        str_builder_append(&names, name.len > 0 ? name : handle);
    }
    return str_builder_finish(&names);
}

void contacts_name_people(const Contacts *contacts, Arena *arena, Message *message)
{
    message->sender_name = contacts_name(contacts, arena, message->sender);
    for (size_t i = 0; i < message->reaction_count; i++) {
        message->reactions[i].sender_name = contacts_name(contacts, arena, message->reactions[i].sender);
    }
}
