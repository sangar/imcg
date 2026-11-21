#include "contacts.h"

#include <sqlite3.h>
#include <stdio.h>
#include <math.h>
#include <string.h>

#include "mc/container/strmap.h"
#include "mc/platform/platform.h"
#include "mc/text/unicode.h"

// NameVotes are the names the cards holding one handle give it, and the
// weight of the accounts giving each. The same person often has a card in
// several accounts, and an old account may still have an old name.
typedef struct NameVotes {
    String *names;
    double *weights;
    size_t count;
    size_t capacity;
} NameVotes;

// people joins the handles found on one card, and the cards that share a
// handle, into one person: each key maps to a String key nearer its root.
struct Contacts {
    StrMap *votes;
    StrMap *people;
};

static const char ADDRESS_BOOK_FILE[] = "AddressBook-v22.abcddb";

// The record's name, or its organization for a company card, for each phone and email.
static const char CONTACT_HANDLES_SQL[] =
    "SELECT COALESCE(NULLIF(TRIM(COALESCE(r.ZFIRSTNAME, '') || ' ' || COALESCE(r.ZLASTNAME, '')), ''),"
    " r.ZORGANIZATION), p.ZFULLNUMBER, r.Z_PK"
    " FROM ZABCDPHONENUMBER p JOIN ZABCDRECORD r ON r.Z_PK = p.ZOWNER"
    " UNION ALL"
    " SELECT COALESCE(NULLIF(TRIM(COALESCE(r.ZFIRSTNAME, '') || ' ' || COALESCE(r.ZLASTNAME, '')), ''),"
    " r.ZORGANIZATION), e.ZADDRESS, r.Z_PK"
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

static void vote(Contacts *contacts, Arena *arena, String key, String name, double weight)
{
    NameVotes *votes = strmap_get(contacts->votes, key);
    if (votes == NULL) {
        votes = arena_push(arena, sizeof *votes);
        *votes = (NameVotes){ 0 };
        strmap_put(contacts->votes, key, votes);
    }
    for (size_t i = 0; i < votes->count; i++) {
        if (str_equal(votes->names[i], name)) {
            votes->weights[i] += weight;
            return;
        }
    }
    size_t capacity = votes->capacity;
    votes->names = arena_grow(arena, votes->names, &capacity, votes->count, sizeof *votes->names);
    votes->weights = arena_grow(arena, votes->weights, &votes->capacity, votes->count, sizeof *votes->weights);
    votes->names[votes->count] = name;
    votes->weights[votes->count++] = weight;
}

static String person_root(const Contacts *contacts, String key)
{
    for (String *parent; (parent = strmap_get(contacts->people, key)) != NULL && !str_equal(*parent, key);) {
        key = *parent;
    }
    return key;
}

static void join_people(Contacts *contacts, Arena *arena, String a, String b)
{
    String root_a = person_root(contacts, a);
    String root_b = person_root(contacts, b);
    String *parent = arena_push(arena, sizeof *parent);
    *parent = root_b;
    strmap_put(contacts->people, root_a, parent);
}

// An account's vote is its number of cards, halved by each month since it last
// changed, so the account in use outweighs small and abandoned ones.
static const double SECONDS_PER_MONTH = 30.0 * 24 * 60 * 60;

static int64_t modified_unix(Arena *arena, String path)
{
    int64_t newest = 0;
    String paths[] = { path, str_concat(arena, path, S("-wal")) };
    for (size_t i = 0; i < 2; i++) {
        FileInfo info;
        if (file_info(paths[i], &info, nullptr) == ERR_OK && info.exists && info.mtime_ns > newest) {
            newest = info.mtime_ns;
        }
    }
    return newest / 1000000000;
}

static double account_weight(Arena *arena, sqlite3 *db, String path)
{
    sqlite3_stmt *statement;
    double cards = 0;
    if (sqlite3_prepare_v2(db, "SELECT count(*) FROM ZABCDRECORD", -1, &statement, NULL) == SQLITE_OK &&
        sqlite3_step(statement) == SQLITE_ROW) {
        cards = (double)sqlite3_column_int64(statement, 0);
    }
    sqlite3_finalize(statement);
    double age = (double)(clock_wall_ns() / 1000000000 - modified_unix(arena, path));
    return cards * exp2(-(age > 0 ? age : 0) / SECONDS_PER_MONTH);
}

// add_address_book adds the handles of one database. One that cannot be read
// adds nothing: names are a nicety, and handles are shown instead.
static void add_address_book(Contacts *contacts, Arena *arena, String path, size_t book)
{
    sqlite3 *db;
    if (sqlite3_open_v2(str_cstr(arena, path), &db, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK) {
        sqlite3_close(db);
        return;
    }
    double weight = account_weight(arena, db, path);
    sqlite3_stmt *statement;
    if (sqlite3_prepare_v2(db, CONTACT_HANDLES_SQL, sizeof CONTACT_HANDLES_SQL, &statement, NULL) == SQLITE_OK) {
        while (sqlite3_step(statement) == SQLITE_ROW) {
            String name = column_string(arena, statement, 0);
            String key = handle_key(arena, column_string(arena, statement, 1));
            if (name.len > 0 && key.len > 0) {
                vote(contacts, arena, key, name, weight);
            }
            if (key.len > 0) {
                String card = str_format(arena, "card %zu %lld", book, (long long)sqlite3_column_int64(statement, 2));
                join_people(contacts, arena, key, card);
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
    contacts->people = strmap_create(arena, 256);
    if (directory.len == 0) {
        return contacts;
    }
    add_address_book(contacts, arena, join_path(arena, directory, S(ADDRESS_BOOK_FILE)), 0);
    String sources = join_path(arena, directory, S("Sources"));
    StringList accounts = { 0 };
    if (dir_list(arena, sources, &accounts, nullptr) == ERR_OK) {
        for (size_t i = 0; i < accounts.count; i++) {
            String account = join_path(arena, sources, accounts.items[i]);
            add_address_book(contacts, arena, join_path(arena, account, S(ADDRESS_BOOK_FILE)), i + 1);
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
        if (votes->weights[i] > votes->weights[best]) {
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
    message->member_name = contacts_name(contacts, arena, message->member);
    for (size_t i = 0; i < message->reaction_count; i++) {
        message->reactions[i].sender_name = contacts_name(contacts, arena, message->reactions[i].sender);
    }
}

// person_of is what a 1:1 chat's handle is merged by: its person when a card
// has it, otherwise the handle itself, so iMessage and SMS chats with one
// number still join.
static String person_of(const Contacts *contacts, Arena *arena, String handle)
{
    return person_root(contacts, handle_key(arena, handle));
}

void contacts_merge_chats(const Contacts *contacts, Arena *arena, Chat *chats, size_t *count)
{
    String *people = arena_push(arena, (*count + 1) * sizeof *people);
    size_t kept = 0;
    for (size_t i = 0; i < *count; i++) {
        Chat chat = chats[i];
        bool one_to_one = !chat.named && chat.participants.count == 1;
        String person = one_to_one ? person_of(contacts, arena, chat.participants.items[0]) : (String){ 0 };
        size_t into = kept;
        for (size_t j = 0; j < kept && person.len > 0; j++) {
            if (str_equal(people[j], person)) {
                into = j;
            }
        }
        if (into == kept) {
            people[kept] = person;
            chats[kept++] = chat;
            continue;
        }
        Chat *newer = &chats[into];
        int64_t *ids = arena_push(arena, (newer->id_count + chat.id_count) * sizeof *ids);
        memcpy(ids, newer->ids, newer->id_count * sizeof *ids);
        memcpy(ids + newer->id_count, chat.ids, chat.id_count * sizeof *ids);
        newer->ids = ids;
        newer->id_count += chat.id_count;
        newer->unread_count += chat.unread_count;
    }
    *count = kept;
}

const Chat *contacts_chat_with_id(const Chat *chats, size_t count, int64_t id)
{
    for (size_t i = 0; i < count; i++) {
        if (chat_ids_contain(chats[i].ids, chats[i].id_count, id)) {
            return &chats[i];
        }
    }
    return nullptr;
}

const Chat *contacts_chat_named(const Chat *chats, size_t count, String name)
{
    for (size_t i = 0; i < count; i++) {
        if (str_equal(chats[i].name, name)) {
            return &chats[i];
        }
    }
    return nullptr;
}

Error contacts_chats(ChatDb *db, const Contacts *contacts, Arena *arena, size_t limit, Chat **chats, size_t *count,
                     Err *err)
{
    Error error = chatdb_chats(db, arena, CHATDB_ALL, chats, count, err);
    if (error != ERR_OK) {
        return error;
    }
    contacts_merge_chats(contacts, arena, *chats, count);
    for (size_t i = 0; i < *count; i++) {
        (*chats)[i].name = contacts_chat_name(contacts, arena, &(*chats)[i]);
    }
    *count = *count < limit ? *count : limit;
    return ERR_OK;
}
