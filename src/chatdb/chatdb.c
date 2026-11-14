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
                                "  JOIN handle h ON h.ROWID = chj.handle_id WHERE chj.chat_id = c.ROWID), c.guid"
                                " FROM chat c"
                                " JOIN chat_message_join cmj ON cmj.chat_id = c.ROWID"
                                " JOIN message m ON m.ROWID = cmj.message_id"
                                " GROUP BY c.ROWID ORDER BY 3 DESC LIMIT ?";

static const char CHAT_GUID_SQL[] = "SELECT guid FROM chat WHERE display_name = ? ORDER BY ROWID DESC LIMIT 1";

// Tapbacks are message rows of their own. associated_message_type is 2000 to
// 2006 for adding one and 3000 to 3006 for taking it back, and
// associated_message_guid names the message as "p:<part>/<guid>" or "bp:<guid>".
enum { REACTION_ADDED = 2000, REACTION_REMOVED = 3000, REACTION_KINDS = 7, REACTION_CUSTOM_EMOJI = 6 };
static const char *const REACTION_EMOJI[REACTION_KINDS] = { "❤️", "👍", "👎", "😂", "‼️", "❓", "" };

#define TARGET_GUID                                                                                            \
    " CASE WHEN instr(m.associated_message_guid, '/') > 0"                                                     \
    " THEN substr(m.associated_message_guid, instr(m.associated_message_guid, '/') + 1)"                       \
    " ELSE substr(m.associated_message_guid, instr(m.associated_message_guid, ':') + 1) END"

// The columns read_messages expects; m is the message, t the message a tapback reacts to.
#define MESSAGE_SELECT                                                                                         \
    "SELECT m.ROWID, cmj.chat_id, m.date, m.is_from_me, COALESCE(h.id, ''), m.text, m.attributedBody,"         \
    " (SELECT group_concat(a.filename, char(10)) FROM message_attachment_join maj"                            \
    "  JOIN attachment a ON a.ROWID = maj.attachment_id WHERE maj.message_id = m.ROWID),"                     \
    " COALESCE(m.date_edited, 0) != 0, COALESCE(m.date_retracted, 0) != 0,"                                    \
    " (SELECT group_concat(r.associated_message_type || char(9) || r.is_from_me || char(9)"                    \
    "   || COALESCE(rh.id, '') || char(9) || COALESCE(r.associated_message_emoji, ''), char(10) ORDER BY r.date)"\
    "  FROM message r LEFT JOIN handle rh ON rh.ROWID = r.handle_id"                                           \
    "  WHERE r.associated_message_guid IN ('p:0/' || m.guid, 'bp:' || m.guid)),"                                                                      \
    " m.associated_message_type, COALESCE(m.associated_message_emoji, ''), t.text, t.attributedBody,"          \
    " m.item_type, m.share_status, m.group_action_type, COALESCE(m.group_title, ''), COALESCE(oh.id, '')"     \
    " FROM message m"                                                                                          \
    " JOIN chat_message_join cmj ON cmj.message_id = m.ROWID"                                                  \
    " LEFT JOIN handle h ON h.ROWID = m.handle_id"                                                             \
    " LEFT JOIN handle oh ON oh.ROWID = m.other_handle"                                                             \
    " LEFT JOIN message t ON m.associated_message_type != 0 AND t.guid =" TARGET_GUID

// item_type marks a system message; group_action_type and share_status say which kind.
enum {
    ITEM_MEMBER_CHANGE = 1,
    ITEM_GROUP_RENAMED = 2,
    ITEM_GROUP_ACTION = 3,
    ITEM_LOCATION_SHARE = 4,
    ITEM_AUDIO_KEPT = 5,
    ITEM_FACETIME = 6,
};

static SystemEvent message_event(int item_type, int share_status, int group_action)
{
    switch (item_type) {
    case ITEM_MEMBER_CHANGE:
        return group_action == 1 ? EVENT_MEMBER_REMOVED : EVENT_MEMBER_ADDED;
    case ITEM_GROUP_RENAMED:
        return EVENT_GROUP_RENAMED;
    case ITEM_GROUP_ACTION:
        return group_action == 2 ? EVENT_GROUP_PHOTO_REMOVED
             : group_action == 1 ? EVENT_GROUP_PHOTO_CHANGED
                                 : EVENT_GROUP_LEFT;
    case ITEM_LOCATION_SHARE:
        return share_status != 0 ? EVENT_LOCATION_STOPPED : EVENT_LOCATION_STARTED;
    case ITEM_AUDIO_KEPT:
        return EVENT_AUDIO_KEPT;
    case ITEM_FACETIME:
        return EVENT_FACETIME;
    default:
        return EVENT_NONE;
    }
}

static const char HISTORY_SQL[] =
    MESSAGE_SELECT " WHERE m.associated_message_type = 0 AND cmj.chat_id IN (SELECT value FROM json_each(?))"
                   " ORDER BY m.date DESC, m.ROWID DESC LIMIT ?";
static const char MESSAGES_AFTER_SQL[] =
    MESSAGE_SELECT " WHERE (m.associated_message_type IN (0, 2000, 2001, 2002, 2003, 2004, 2005, 2006,"
                   " 3000, 3001, 3002, 3003, 3004, 3005, 3006))"
                   " AND m.ROWID > ? ORDER BY m.ROWID LIMIT ?";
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
static String message_text(Arena *arena, sqlite3_stmt *statement, int text_column, int body_column)
{
    String text = column_text(arena, statement, text_column);
    String decoded;
    if (text.len == 0 && typedstream_text(column_blob(statement, body_column), &decoded, nullptr) == ERR_OK) {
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
            .guid = column_text(arena, statement, 5),
        };
    }
    sqlite3_finalize(statement);
    if (status != SQLITE_DONE) {
        return sqlite_error(db, err, "cannot list chats");
    }
    for (size_t i = 0; i < n; i++) {
        items[i].ids = arena_push(arena, sizeof *items[i].ids);
        items[i].ids[0] = items[i].id;
        items[i].id_count = 1;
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

static String reaction_emoji(int kind, String custom)
{
    return kind == REACTION_CUSTOM_EMOJI ? custom : S(REACTION_EMOJI[kind]);
}

// reactions_now replays rows of "type\tfrom_me\thandle\temoji", oldest first,
// so a tapback taken back, or replaced by the same person's next one, is gone.
static void reactions_now(Arena *arena, String rows, Reaction **reactions, size_t *count)
{
    StringList lines = strlist_from_lines(arena, rows);
    Reaction *items = arena_push(arena, (lines.count + 1) * sizeof *items);
    size_t n = 0;
    for (size_t i = 0; i < lines.count; i++) {
        StringList fields = str_split(arena, lines.items[i], '\t');
        int64_t type;
        if (fields.count != 4 || !str_parse_i64(fields.items[0], &type)) {
            continue;
        }
        Reaction reaction = { .from_me = str_equal(fields.items[1], S("1")) };
        reaction.sender = reaction.from_me ? (String){ 0 } : fields.items[2];
        for (size_t j = 0; j < n; j++) {
            if (items[j].from_me == reaction.from_me && str_equal(items[j].sender, reaction.sender)) {
                items[j] = items[--n];
                break;
            }
        }
        int64_t kind = type - REACTION_ADDED;
        if (kind >= 0 && kind < REACTION_KINDS) {
            reaction.emoji = reaction_emoji((int)kind, fields.items[3]);
            items[n++] = reaction;
        }
    }
    *reactions = items;
    *count = n;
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
        Message *message = &items[n++];
        *message = (Message){
            .id = sqlite3_column_int64(statement, 0),
            .chat_id = sqlite3_column_int64(statement, 1),
            .sent_unix = apple_date_to_unix(sqlite3_column_int64(statement, 2)),
            .from_me = from_me,
            .sender = from_me ? (String){ 0 } : column_text(arena, statement, 4),
            .text = message_text(arena, statement, 5, 6),
            .attachments = attachment_paths(arena, home, column_text(arena, statement, 7)),
            .edited = sqlite3_column_int(statement, 8) != 0,
            .unsent = sqlite3_column_int(statement, 9) != 0,
        };
        message->event = message_event(sqlite3_column_int(statement, 15), sqlite3_column_int(statement, 16),
                                       sqlite3_column_int(statement, 17));
        message->group_title = column_text(arena, statement, 18);
        message->member = column_text(arena, statement, 19);
        reactions_now(arena, column_text(arena, statement, 10), &message->reactions, &message->reaction_count);
        int type = sqlite3_column_int(statement, 11);
        if (type >= REACTION_ADDED) {
            message->removed = type >= REACTION_REMOVED;
            int kind = type - (message->removed ? REACTION_REMOVED : REACTION_ADDED);
            message->reaction = reaction_emoji(kind, column_text(arena, statement, 12));
            message->text = message_text(arena, statement, 13, 14);
        }
    }
    sqlite3_finalize(statement);
    if (status != SQLITE_DONE) {
        return sqlite_error(db, err, "cannot read messages");
    }
    *messages = items;
    *count = n;
    return ERR_OK;
}

bool chat_ids_contain(const int64_t *ids, size_t count, int64_t id)
{
    for (size_t i = 0; i < count; i++) {
        if (ids[i] == id) {
            return true;
        }
    }
    return false;
}

// id_array is ids as a JSON array, for json_each.
static String id_array(Arena *arena, const int64_t *ids, size_t count)
{
    StringBuilder array = str_builder_create(arena, 64);
    str_builder_append_char(&array, '[');
    for (size_t i = 0; i < count; i++) {
        str_builder_append_format(&array, i == 0 ? "%lld" : ",%lld", (long long)ids[i]);
    }
    str_builder_append_char(&array, ']');
    return str_builder_finish(&array);
}

Error chatdb_history(ChatDb *db, Arena *arena, const int64_t *chat_ids, size_t id_count, size_t limit,
                     Message **messages, size_t *count, Err *err)
{
    sqlite3_stmt *statement;
    Error error = prepare(db, HISTORY_SQL, sizeof HISTORY_SQL, &statement, err);
    if (error != ERR_OK) {
        return error;
    }
    String ids = id_array(arena, chat_ids, id_count);
    sqlite3_bind_text(statement, 1, ids.data, (int)ids.len, SQLITE_STATIC);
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
