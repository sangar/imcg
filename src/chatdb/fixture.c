#include "fixture.h"

#include <assert.h>
#include <sqlite3.h>
#include <stdio.h>

struct ChatDbFixture {
    sqlite3 *handle;
};

static const char FIXTURE_SCHEMA[] =
    "PRAGMA journal_mode = WAL;"
    "CREATE TABLE handle (ROWID INTEGER PRIMARY KEY, id TEXT);"
    "CREATE TABLE chat (ROWID INTEGER PRIMARY KEY, chat_identifier TEXT, display_name TEXT, guid TEXT,"
    " service_name TEXT, account_id TEXT, account_login TEXT, last_addressed_handle TEXT);"
    "CREATE TABLE message (ROWID INTEGER PRIMARY KEY, text TEXT, attributedBody BLOB, handle_id INTEGER,"
    " date INTEGER, is_from_me INTEGER, associated_message_type INTEGER DEFAULT 0, guid TEXT,"
    " date_edited INTEGER DEFAULT 0, date_retracted INTEGER DEFAULT 0, associated_message_guid TEXT,"
    " associated_message_emoji TEXT, item_type INTEGER DEFAULT 0, share_status INTEGER DEFAULT 0,"
    " group_action_type INTEGER DEFAULT 0, group_title TEXT, other_handle INTEGER DEFAULT 0,"
    " is_read INTEGER DEFAULT 0, date_read INTEGER DEFAULT 0, thread_originator_guid TEXT,"
    " destination_caller_id TEXT);"
    "CREATE TABLE chat_message_join (chat_id INTEGER, message_id INTEGER);"
    "CREATE TABLE attachment (ROWID INTEGER PRIMARY KEY, filename TEXT, transfer_name TEXT, uti TEXT,"
    " mime_type TEXT, total_bytes INTEGER, is_sticker INTEGER);"
    "CREATE TABLE message_attachment_join (message_id INTEGER, attachment_id INTEGER);"
    "CREATE TABLE chat_handle_join (chat_id INTEGER, handle_id INTEGER);"
    "INSERT INTO chat_handle_join VALUES (1, 1), (2, 1), (2, 2);"
    "INSERT INTO handle VALUES (1, '+4700000001'), (2, 'friend@example.com');"
    "INSERT INTO chat VALUES (1, '+4700000001', '', 'iMessage;-;+4700000001', 'iMessage', 'acct-1', 'E:me@example.com',"
    " 'me@example.com'), (2, 'chat42', 'Hiking', 'iMessage;+;chat42', 'iMessage', NULL, NULL, NULL);";

static void must(int status)
{
    assert(status == SQLITE_OK || status == SQLITE_DONE);
}

ChatDbFixture *chatdb_fixture_open(Arena *arena, const char *path)
{
    char wal[1024];
    snprintf(wal, sizeof wal, "%s-wal", path);
    remove(path);
    remove(wal);
    ChatDbFixture *fixture = arena_push(arena, sizeof *fixture);
    must(sqlite3_open(path, &fixture->handle));
    must(sqlite3_exec(fixture->handle, FIXTURE_SCHEMA, NULL, NULL, NULL));
    return fixture;
}

void chatdb_fixture_add(ChatDbFixture *fixture, FixtureMessage message)
{
    sqlite3_stmt *statement;
    must(sqlite3_exec(fixture->handle, "BEGIN", NULL, NULL, NULL));
    must(sqlite3_prepare_v2(fixture->handle, "INSERT INTO message VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, 'msg-' || ?1, ?8 * ?5, ?9 * ?5,"
                            " CASE WHEN ?10 > 0 THEN 'p:0/msg-' || ?10 END, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?17 * ?5,"
                            " CASE WHEN ?18 > 0 THEN 'msg-' || ?18 END, CASE WHEN ?6 THEN 'me@example.com' END)", -1, &statement, NULL));
    sqlite3_bind_int64(statement, 1, message.id);
    if (message.text != NULL) {
        sqlite3_bind_text(statement, 2, message.text, -1, SQLITE_STATIC);
    }
    if (message.body.len > 0) {
        sqlite3_bind_blob(statement, 3, message.body.data, (int)message.body.len, SQLITE_STATIC);
    }
    sqlite3_bind_int64(statement, 4, message.handle);
    sqlite3_bind_int64(statement, 5, message.seconds * NANOSECONDS_PER_SECOND);
    sqlite3_bind_int(statement, 6, message.from_me ? 1 : 0);
    sqlite3_bind_int(statement, 7, message.reaction);
    sqlite3_bind_int(statement, 8, message.edited ? 1 : 0);
    sqlite3_bind_int(statement, 9, message.unsent ? 1 : 0);
    sqlite3_bind_int64(statement, 10, message.reacts_to);
    if (message.emoji != NULL) {
        sqlite3_bind_text(statement, 11, message.emoji, -1, SQLITE_STATIC);
    }
    sqlite3_bind_int(statement, 12, message.item_type);
    sqlite3_bind_int(statement, 13, message.share_status);
    sqlite3_bind_int(statement, 14, message.group_action);
    if (message.group_title != NULL) {
        sqlite3_bind_text(statement, 15, message.group_title, -1, SQLITE_STATIC);
    }
    sqlite3_bind_int64(statement, 16, message.other_handle);
    sqlite3_bind_int(statement, 17, message.read ? 1 : 0);
    sqlite3_bind_int64(statement, 18, message.replies_to);
    must(sqlite3_step(statement));
    must(sqlite3_finalize(statement));

    must(sqlite3_prepare_v2(fixture->handle, "INSERT INTO chat_message_join VALUES (?, ?)", -1, &statement, NULL));
    sqlite3_bind_int64(statement, 1, message.chat);
    sqlite3_bind_int64(statement, 2, message.id);
    must(sqlite3_step(statement));
    must(sqlite3_finalize(statement));

    if (message.attachment != NULL) {
        must(sqlite3_prepare_v2(fixture->handle,
                                "INSERT INTO attachment (filename, transfer_name, uti, mime_type, total_bytes, is_sticker)"
                                " VALUES (?, 'photo.heic', 'public.heic', ?, 2048, 0)",
                                -1, &statement, NULL));
        sqlite3_bind_text(statement, 1, message.attachment, -1, SQLITE_STATIC);
        const char *type = message.attachment_type != NULL ? message.attachment_type : "image/heic";
        sqlite3_bind_text(statement, 2, type, -1, SQLITE_STATIC);
        must(sqlite3_step(statement));
        must(sqlite3_finalize(statement));
        must(sqlite3_prepare_v2(fixture->handle, "INSERT INTO message_attachment_join VALUES (?, last_insert_rowid())",
                                -1, &statement, NULL));
        sqlite3_bind_int64(statement, 1, message.id);
        must(sqlite3_step(statement));
        must(sqlite3_finalize(statement));
    }
    must(sqlite3_exec(fixture->handle, "COMMIT", NULL, NULL, NULL));
}

void chatdb_fixture_close(ChatDbFixture *fixture)
{
    sqlite3_close(fixture->handle);
}
