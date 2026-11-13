#include "chatdb.h"

#include <sqlite3.h>
#include <stdio.h>

#include "mc/platform/platform.h"
#include "../typedstream.h"

struct ChatDb {
    sqlite3 *handle;
};

// message.date counts nanoseconds from 2001-01-01, Apple's reference date.
enum : int64_t { APPLE_EPOCH_UNIX = 978307200, NANOSECONDS_PER_SECOND = 1000000000 };

static const char FULL_DISK_ACCESS_HINT[] =
    "grant your terminal Full Disk Access in System Settings > Privacy & Security";

static const char CHATS_SQL[] = "SELECT c.ROWID, COALESCE(NULLIF(c.display_name, ''), c.chat_identifier), MAX(m.date),"
                                " COALESCE(c.display_name, '') != '',"
                                " (SELECT group_concat(h.id, char(10)) FROM chat_handle_join chj"
                                "  JOIN handle h ON h.ROWID = chj.handle_id WHERE chj.chat_id = c.ROWID)"
                                " FROM chat c"
                                " JOIN chat_message_join cmj ON cmj.chat_id = c.ROWID"
                                " JOIN message m ON m.ROWID = cmj.message_id"
                                " GROUP BY c.ROWID ORDER BY 3 DESC LIMIT ?";

static const char CHAT_GUID_SQL[] = "SELECT guid FROM chat WHERE display_name = ? ORDER BY ROWID DESC LIMIT 1";

// Reactions (tapbacks) are rows of their own with associated_message_type set.
#define MESSAGE_SELECT                                                                                         \
    "SELECT m.ROWID, cmj.chat_id, m.date, m.is_from_me, COALESCE(h.id, ''), m.text, m.attributedBody,"         \
    " (SELECT group_concat(a.filename, char(10)) FROM message_attachment_join maj"                            \
    "  JOIN attachment a ON a.ROWID = maj.attachment_id WHERE maj.message_id = m.ROWID)"                      \
    " FROM message m"                                                                                          \
    " JOIN chat_message_join cmj ON cmj.message_id = m.ROWID"                                                  \
    " LEFT JOIN handle h ON h.ROWID = m.handle_id"                                                             \
    " WHERE m.associated_message_type = 0"

static const char HISTORY_SQL[] = MESSAGE_SELECT " AND cmj.chat_id = ? ORDER BY m.date DESC, m.ROWID DESC LIMIT ?";
static const char MESSAGES_AFTER_SQL[] = MESSAGE_SELECT " AND m.ROWID > ? ORDER BY m.ROWID LIMIT ?";
static const char LAST_MESSAGE_ID_SQL[] = "SELECT COALESCE(MAX(ROWID), 0) FROM message";

static int64_t apple_date_to_unix(int64_t date)
{
    return date / NANOSECONDS_PER_SECOND + APPLE_EPOCH_UNIX;
}

static String column_text(Arena *arena, sqlite3_stmt *statement, int column)
{
    const char *data = (const char *)sqlite3_column_text(statement, column);
    size_t len = (size_t)sqlite3_column_bytes(statement, column);
    return data == NULL ? (String){ 0 } : str_copy(arena, (String){ data, len });
}

static String column_blob(sqlite3_stmt *statement, int column)
{
    const void *data = sqlite3_column_blob(statement, column);
    return (String){ data, (size_t)sqlite3_column_bytes(statement, column) };
}

// Messages puts U+FFFC OBJECT REPLACEMENT CHARACTER in the text where each attachment sits.
static const char ATTACHMENT_MARK[] = "\xEF\xBF\xBC";

// attachment_paths expands the "~/Library/..." filenames chat.db keeps.
static StringList attachment_paths(Arena *arena, String home, String filenames)
{
    StringList paths = strlist_from_lines(arena, filenames);
    for (size_t i = 0; i < paths.count; i++) {
        if (str_starts_with(paths.items[i], S("~/"))) {
            paths.items[i] = str_concat(arena, home, str_slice(paths.items[i], 1, paths.items[i].len));
        }
    }
    return paths;
}

// message_text prefers the text column; newer messages leave it empty and keep
// the body in attributedBody. A body that does not decode reads as no text.
static String message_text(Arena *arena, sqlite3_stmt *statement)
{
    String text = column_text(arena, statement, 5);
    String decoded;
    if (text.len == 0 && typedstream_text(column_blob(statement, 6), &decoded, nullptr) == ERR_OK) {
        text = decoded;
    }
    return str_trim(str_replace_all(arena, text, S(ATTACHMENT_MARK), S("")));
}

[[nodiscard]] static Error sqlite_error(ChatDb *db, Err *err, const char *what)
{
    return err_set(err, ERR_IO, "%s: %s", what, sqlite3_errmsg(db->handle));
}

[[nodiscard]] static Error prepare(ChatDb *db, const char *sql, size_t sql_len, sqlite3_stmt **statement, Err *err)
{
    if (sqlite3_prepare_v2(db->handle, sql, (int)sql_len, statement, NULL) != SQLITE_OK) {
        return sqlite_error(db, err, "cannot query chat.db");
    }
    return ERR_OK;
}

String chatdb_default_path(Arena *arena)
{
    String home = env_home(arena);
    size_t capacity = home.len + sizeof "/Library/Messages/chat.db";
    char *path = arena_push(arena, capacity);
    int len = snprintf(path, capacity, "%.*s/Library/Messages/chat.db", (int)home.len, home.data);
    return (String){ path, (size_t)len };
}

Error chatdb_open(Arena *arena, String path, ChatDb **db, Err *err)
{
    ChatDb *opened = arena_push(arena, sizeof *opened);
    String path_z = str_copy(arena, path);
    // Reading the schema is the first access the sandbox can refuse.
    if (sqlite3_open_v2(path_z.data, &opened->handle, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK ||
        sqlite3_exec(opened->handle, "SELECT 1 FROM message LIMIT 1", NULL, NULL, NULL) != SQLITE_OK) {
        Error code = err_set(err, ERR_PLATFORM, "cannot read %s: %s; %s", path_z.data, sqlite3_errmsg(opened->handle),
                             FULL_DISK_ACCESS_HINT);
        sqlite3_close(opened->handle);
        return code;
    }
    *db = opened;
    return ERR_OK;
}

void chatdb_close(ChatDb *db)
{
    sqlite3_close(db->handle);
}

Error chatdb_chats(ChatDb *db, Arena *arena, size_t limit, Chat **chats, size_t *count, Err *err)
{
    sqlite3_stmt *statement;
    Error error = prepare(db, CHATS_SQL, sizeof CHATS_SQL, &statement, err);
    if (error != ERR_OK) {
        return error;
    }
    sqlite3_bind_int64(statement, 1, (sqlite3_int64)limit);
    Chat *items = NULL;
    size_t capacity = 0;
    size_t n = 0;
    int status;
    while ((status = sqlite3_step(statement)) == SQLITE_ROW) {
        items = arena_grow(arena, items, &capacity, n, sizeof *items);
        items[n++] = (Chat){
            .id = sqlite3_column_int64(statement, 0),
            .name = column_text(arena, statement, 1),
            .last_message_unix = apple_date_to_unix(sqlite3_column_int64(statement, 2)),
            .named = sqlite3_column_int(statement, 3) != 0,
            .participants = strlist_from_lines(arena, column_text(arena, statement, 4)),
        };
    }
    sqlite3_finalize(statement);
    if (status != SQLITE_DONE) {
        return sqlite_error(db, err, "cannot list chats");
    }
    *chats = items;
    *count = n;
    return ERR_OK;
}

Error chatdb_chat_guid(ChatDb *db, Arena *arena, String name, String *guid, Err *err)
{
    sqlite3_stmt *statement;
    Error error = prepare(db, CHAT_GUID_SQL, sizeof CHAT_GUID_SQL, &statement, err);
    if (error != ERR_OK) {
        return error;
    }
    sqlite3_bind_text(statement, 1, name.data, (int)name.len, SQLITE_TRANSIENT);
    int status = sqlite3_step(statement);
    if (status == SQLITE_ROW) {
        *guid = column_text(arena, statement, 0);
    }
    sqlite3_finalize(statement);
    if (status == SQLITE_DONE) {
        return err_set(err, ERR_NOT_FOUND, "no chat named '%.*s' in Messages", (int)name.len, name.data);
    }
    if (status != SQLITE_ROW) {
        return sqlite_error(db, err, "cannot find chat");
    }
    return ERR_OK;
}

// read_messages steps statement, bound by the caller, into messages, and finalizes it.
[[nodiscard]] static Error read_messages(ChatDb *db, Arena *arena, sqlite3_stmt *statement, Message **messages,
                                         size_t *count, Err *err)
{
    String home = env_home(arena);
    Message *items = NULL;
    size_t capacity = 0;
    size_t n = 0;
    int status;
    while ((status = sqlite3_step(statement)) == SQLITE_ROW) {
        items = arena_grow(arena, items, &capacity, n, sizeof *items);
        bool from_me = sqlite3_column_int(statement, 3) != 0;
        items[n++] = (Message){
            .id = sqlite3_column_int64(statement, 0),
            .chat_id = sqlite3_column_int64(statement, 1),
            .sent_unix = apple_date_to_unix(sqlite3_column_int64(statement, 2)),
            .from_me = from_me,
            .sender = from_me ? (String){ 0 } : column_text(arena, statement, 4),
            .text = message_text(arena, statement),
            .attachments = attachment_paths(arena, home, column_text(arena, statement, 7)),
        };
    }
    sqlite3_finalize(statement);
    if (status != SQLITE_DONE) {
        return sqlite_error(db, err, "cannot read messages");
    }
    *messages = items;
    *count = n;
    return ERR_OK;
}

Error chatdb_history(ChatDb *db, Arena *arena, int64_t chat_id, size_t limit, Message **messages, size_t *count,
                     Err *err)
{
    sqlite3_stmt *statement;
    Error error = prepare(db, HISTORY_SQL, sizeof HISTORY_SQL, &statement, err);
    if (error != ERR_OK) {
        return error;
    }
    sqlite3_bind_int64(statement, 1, chat_id);
    sqlite3_bind_int64(statement, 2, (sqlite3_int64)limit);
    error = read_messages(db, arena, statement, messages, count, err);
    if (error != ERR_OK) {
        return error;
    }
    Message *items = *messages;
    size_t n = *count;
    for (size_t i = 0; i < n / 2; i++) {
        Message swap = items[i];
        items[i] = items[n - 1 - i];
        items[n - 1 - i] = swap;
    }
    return ERR_OK;
}

Error chatdb_messages_after(ChatDb *db, Arena *arena, int64_t after_id, size_t limit, Message **messages,
                            size_t *count, Err *err)
{
    sqlite3_stmt *statement;
    Error error = prepare(db, MESSAGES_AFTER_SQL, sizeof MESSAGES_AFTER_SQL, &statement, err);
    if (error != ERR_OK) {
        return error;
    }
    sqlite3_bind_int64(statement, 1, after_id);
    sqlite3_bind_int64(statement, 2, (sqlite3_int64)limit);
    return read_messages(db, arena, statement, messages, count, err);
}

Error chatdb_last_message_id(ChatDb *db, int64_t *id, Err *err)
{
    sqlite3_stmt *statement;
    Error error = prepare(db, LAST_MESSAGE_ID_SQL, sizeof LAST_MESSAGE_ID_SQL, &statement, err);
    if (error != ERR_OK) {
        return error;
    }
    bool found = sqlite3_step(statement) == SQLITE_ROW;
    *id = found ? sqlite3_column_int64(statement, 0) : 0;
    sqlite3_finalize(statement);
    return found ? ERR_OK : sqlite_error(db, err, "cannot read the last message");
}
