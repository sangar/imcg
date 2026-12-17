#include "chatdb.h"

#include <sqlite3.h>
#include <stdio.h>

#include "mc/encoding/json.h"
#include "mc/platform/platform.h"
#include "../typedstream.h"

struct ChatDb {
    sqlite3 *handle;
};

// message.date counts nanoseconds from 2001-01-01, Apple's reference date.
enum : int64_t { APPLE_EPOCH_UNIX = 978307200, NANOSECONDS_PER_SECOND = 1000000000, NANOSECONDS_PER_MS = 1000000 };

static const char FULL_DISK_ACCESS_HINT[] =
    "grant your terminal Full Disk Access in System Settings > Privacy & Security";

static const char CHATS_SQL[] = "SELECT c.ROWID, COALESCE(NULLIF(c.display_name, ''), c.chat_identifier), MAX(m.date),"
                                " COALESCE(c.display_name, '') != '',"
                                " (SELECT group_concat(h.id, char(10)) FROM chat_handle_join chj"
                                "  JOIN handle h ON h.ROWID = chj.handle_id WHERE chj.chat_id = c.ROWID), c.guid,"
                                " SUM(m.is_from_me = 0 AND m.is_read = 0 AND m.associated_message_type = 0 AND m.item_type = 0),"
                                " COALESCE(c.chat_identifier, ''), COALESCE(c.service_name, ''), COALESCE(c.account_id, ''),"
                                " COALESCE(c.account_login, ''), COALESCE(c.last_addressed_handle, '')"
                                " FROM chat c"
                                " JOIN chat_message_join cmj ON cmj.chat_id = c.ROWID"
                                " JOIN message m ON m.ROWID = cmj.message_id"
                                " GROUP BY c.ROWID ORDER BY 3 DESC LIMIT ?";

// Tapbacks are message rows of their own. associated_message_type is 2000 to
// 2006 for adding one and 3000 to 3006 for taking it back, and
// associated_message_guid names the message as "p:<part>/<guid>" or "bp:<guid>".
enum { REACTION_ADDED = 2000, REACTION_REMOVED = 3000, REACTION_KINDS = 7, REACTION_CUSTOM_EMOJI = 6 };
static const char *const REACTION_EMOJI[REACTION_KINDS] = { "❤️", "👍", "👎", "😂", "‼️", "❓", "" };
static const char *const REACTION_TYPE[REACTION_KINDS] = { "love", "like", "dislike", "laugh", "emphasis", "question",
                                                           "custom" };

#define TARGET_GUID                                                                                            \
    " CASE WHEN instr(m.associated_message_guid, '/') > 0"                                                     \
    " THEN substr(m.associated_message_guid, instr(m.associated_message_guid, '/') + 1)"                       \
    " ELSE substr(m.associated_message_guid, instr(m.associated_message_guid, ':') + 1) END"

// The columns read_messages expects; m is the message, t the message a tapback reacts to.
#define MESSAGE_SELECT                                                                                         \
    "SELECT m.ROWID, cmj.chat_id, m.date, m.is_from_me, COALESCE(h.id, ''), m.text, m.attributedBody,"         \
    " (SELECT group_concat(COALESCE(a.filename, '') || char(31) || COALESCE(a.transfer_name, '') || char(31)"               \
    "   || COALESCE(a.uti, '') || char(31) || COALESCE(a.mime_type, '') || char(31)"                          \
    "   || COALESCE(a.total_bytes, 0) || char(31) || COALESCE(a.is_sticker, 0), char(30))"                    \
    "  FROM message_attachment_join maj JOIN attachment a ON a.ROWID = maj.attachment_id"                     \
    "  WHERE maj.message_id = m.ROWID),"                                                                      \
    " COALESCE(m.date_edited, 0), COALESCE(m.date_retracted, 0),"                                              \
    " (SELECT group_concat(r.associated_message_type || char(9) || r.is_from_me || char(9)"                    \
    "   || CASE WHEN r.is_from_me THEN COALESCE(r.destination_caller_id, '') ELSE COALESCE(rh.id, '') END"         \
    "   || char(9) || COALESCE(r.associated_message_emoji, '') || char(9) || r.ROWID"     \
    "   || char(9) || r.date, char(10) ORDER BY r.date)"                                                        \
    "  FROM message r LEFT JOIN handle rh ON rh.ROWID = r.handle_id"                                           \
    "  WHERE r.associated_message_guid IN ('p:0/' || m.guid, 'bp:' || m.guid)),"                                                                      \
    " m.associated_message_type, COALESCE(m.associated_message_emoji, ''), t.text, t.attributedBody,"          \
    " m.item_type, m.share_status, m.group_action_type, COALESCE(m.group_title, ''), COALESCE(oh.id, ''),"     \
    " CASE WHEN m.is_from_me THEN COALESCE(m.date_read, 0) != 0 ELSE m.is_read END,"                         \
    " COALESCE(m.guid, ''), COALESCE(m.thread_originator_guid, ''), COALESCE(m.destination_caller_id, ''),"    \
    " COALESCE(m.date_read, 0), CASE WHEN m.associated_message_type != 0 THEN" TARGET_GUID " END"              \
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

// MESSAGE_KEPT is MessageFilter as SQL, bound by bind_filter.
#define MESSAGE_KEPT                                                                                           \
    " AND (:start = 0 OR m.date >= :start) AND (:end = 0 OR m.date < :end)"                                     \
    " AND (:senders = '[]' OR lower(CASE WHEN m.is_from_me = 1 AND COALESCE(m.destination_caller_id, '') != ''" \
    "  THEN m.destination_caller_id ELSE COALESCE(NULLIF(h.id, ''), m.destination_caller_id, '') END)"           \
    "  IN (SELECT lower(value) FROM json_each(:senders)))"

static const char HISTORY_SQL[] =
    MESSAGE_SELECT " WHERE m.associated_message_type = 0 AND cmj.chat_id IN (SELECT value FROM json_each(:chats))"
                   MESSAGE_KEPT " ORDER BY m.date DESC, m.ROWID DESC LIMIT :limit";
static const char MESSAGES_BETWEEN_SQL[] =
    MESSAGE_SELECT " WHERE (m.associated_message_type IN (0, 2000, 2001, 2002, 2003, 2004, 2005, 2006,"
                   " 3000, 3001, 3002, 3003, 3004, 3005, 3006))"
                   " AND m.ROWID > :after AND m.ROWID <= :through" MESSAGE_KEPT " ORDER BY m.ROWID";
static const char LAST_MESSAGE_ID_SQL[] = "SELECT COALESCE(MAX(ROWID), 0) FROM message";

// unix_ms_to_apple_date needs unix_ms within CLI_MAX_YEAR, past which the
// nanoseconds overflow.
static int64_t unix_ms_to_apple_date(int64_t unix_ms)
{
    return (unix_ms - APPLE_EPOCH_UNIX * 1000) * NANOSECONDS_PER_MS;
}

// apple_date_to_unix_ms keeps 0 as 0, since chat.db uses it for no date.
static int64_t apple_date_to_unix_ms(int64_t date)
{
    return date == 0 ? 0 : date / NANOSECONDS_PER_MS + APPLE_EPOCH_UNIX * 1000;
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

enum { ATTACHMENT_FIELDS = 6 };

// read_attachments parses rows of fields, as MESSAGE_SELECT joins them, and
// expands the "~/Library/..." filenames chat.db keeps.
static void read_attachments(Arena *arena, String home, String rows, Attachment **attachments, size_t *count)
{
    StringList records = rows.len == 0 ? (StringList){ 0 } : str_split(arena, rows, '\x1e');
    Attachment *items = arena_push(arena, (records.count + 1) * sizeof *items);
    size_t n = 0;
    for (size_t i = 0; i < records.count; i++) {
        StringList fields = str_split(arena, records.items[i], '\x1f');
        if (fields.count != ATTACHMENT_FIELDS) {
            continue;
        }
        String path = fields.items[0];
        if (str_starts_with(path, S("~/"))) {
            path = str_concat(arena, home, str_slice(path, 1, path.len));
        }
        int64_t bytes = 0;
        (void)str_parse_i64(fields.items[4], &bytes);
        FileInfo info;
        bool exists = file_info_follow(path, &info, nullptr) == ERR_OK && info.exists;
        items[n++] = (Attachment){
            .path = path,
            .filename = fields.items[0],
            .transfer_name = fields.items[1],
            .uti = fields.items[2],
            .mime_type = fields.items[3],
            .total_bytes = bytes,
            .is_sticker = str_equal(fields.items[5], S("1")),
            .missing = !exists,
        };
    }
    *attachments = items;
    *count = n;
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

void chatdb_interrupt(ChatDb *db)
{
    sqlite3_interrupt(db->handle);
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
            .last_message_ms = apple_date_to_unix_ms(sqlite3_column_int64(statement, 2)),
            .named = sqlite3_column_int(statement, 3) != 0,
            .participants = strlist_from_lines(arena, column_text(arena, statement, 4)),
            .guid = column_text(arena, statement, 5),
            .unread_count = (size_t)sqlite3_column_int64(statement, 6),
            .identifier = column_text(arena, statement, 7),
            .service = column_text(arena, statement, 8),
            .account_id = column_text(arena, statement, 9),
            .account_login = column_text(arena, statement, 10),
            .last_addressed_handle = column_text(arena, statement, 11),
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

bool chat_is_group(const Chat *chat)
{
    return str_contains(chat->identifier, S(";+;")) || str_contains(chat->guid, S(";+;"));
}

static String reaction_emoji(int kind, String custom)
{
    return kind == REACTION_CUSTOM_EMOJI ? custom : S(REACTION_EMOJI[kind]);
}

enum { REACTION_FIELDS = 6 };

// reactions_now replays rows of "type\tfrom_me\thandle\temoji\tid\tdate", oldest first,
// so a tapback taken back, or replaced by the same person's next one, is gone.
static void reactions_now(Arena *arena, String rows, Reaction **reactions, size_t *count)
{
    StringList lines = strlist_from_lines(arena, rows);
    Reaction *items = arena_push(arena, (lines.count + 1) * sizeof *items);
    size_t n = 0;
    for (size_t i = 0; i < lines.count; i++) {
        StringList fields = str_split(arena, lines.items[i], '\t');
        int64_t type;
        int64_t id;
        int64_t date;
        if (fields.count != REACTION_FIELDS || !str_parse_i64(fields.items[0], &type) ||
            !str_parse_i64(fields.items[4], &id) || !str_parse_i64(fields.items[5], &date)) {
            continue;
        }
        Reaction reaction = { .id = id, .from_me = str_equal(fields.items[1], S("1")),
                              .sent_ms = apple_date_to_unix_ms(date) };
        reaction.sender = fields.items[2];
        for (size_t j = 0; j < n; j++) {
            if (items[j].from_me == reaction.from_me && (reaction.from_me || str_equal(items[j].sender, reaction.sender))) {
                items[j] = items[--n];
                break;
            }
        }
        int64_t kind = type - REACTION_ADDED;
        if (kind >= 0 && kind < REACTION_KINDS) {
            reaction.emoji = reaction_emoji((int)kind, fields.items[3]);
            reaction.type = S(REACTION_TYPE[kind]);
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
            .sent_ms = apple_date_to_unix_ms(sqlite3_column_int64(statement, 2)),
            .from_me = from_me,
            .sender = from_me ? (String){ 0 } : column_text(arena, statement, 4),
            .text = message_text(arena, statement, 5, 6),
            .edited_ms = apple_date_to_unix_ms(sqlite3_column_int64(statement, 8)),
            .unsent_ms = apple_date_to_unix_ms(sqlite3_column_int64(statement, 9)),
            .read = sqlite3_column_int(statement, 20) != 0,
            .guid = column_text(arena, statement, 21),
            .thread_originator_guid = column_text(arena, statement, 22),
            .destination_caller_id = column_text(arena, statement, 23),
            .read_ms = apple_date_to_unix_ms(sqlite3_column_int64(statement, 24)),
        };
        read_attachments(arena, home, column_text(arena, statement, 7), &message->attachments,
                         &message->attachment_count);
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
            message->reaction_type = S(REACTION_TYPE[kind]);
            message->reacted_to_guid = column_text(arena, statement, 25);
            message->reacted_to_text = message_text(arena, statement, 13, 14);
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

static void bind_int(sqlite3_stmt *statement, const char *name, int64_t value)
{
    sqlite3_bind_int64(statement, sqlite3_bind_parameter_index(statement, name), value);
}

static void bind_text(sqlite3_stmt *statement, const char *name, String value)
{
    sqlite3_bind_text(statement, sqlite3_bind_parameter_index(statement, name), value.data, (int)value.len,
                      SQLITE_STATIC);
}

static void bind_filter(Arena *arena, sqlite3_stmt *statement, const MessageFilter *filter)
{
    bind_int(statement, ":start", filter->start_ms == 0 ? 0 : unix_ms_to_apple_date(filter->start_ms));
    bind_int(statement, ":end", filter->end_ms == 0 ? 0 : unix_ms_to_apple_date(filter->end_ms));
    StringBuilder senders = str_builder_create(arena, 64);
    str_builder_append_char(&senders, '[');
    for (size_t i = 0; i < filter->senders.count; i++) {
        str_builder_append(&senders, i == 0 ? S("") : S(","));
        json_append_quoted(&senders, filter->senders.items[i]);
    }
    str_builder_append_char(&senders, ']');
    bind_text(statement, ":senders", str_builder_finish(&senders));
}

Error chatdb_history(ChatDb *db, Arena *arena, const int64_t *chat_ids, size_t id_count, size_t limit,
                     const MessageFilter *filter, Message **messages, size_t *count, Err *err)
{
    sqlite3_stmt *statement;
    Error error = prepare(db, HISTORY_SQL, sizeof HISTORY_SQL, &statement, err);
    if (error != ERR_OK) {
        return error;
    }
    bind_text(statement, ":chats", id_array(arena, chat_ids, id_count));
    bind_int(statement, ":limit", (int64_t)limit);
    bind_filter(arena, statement, filter);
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

Error chatdb_messages_between(ChatDb *db, Arena *arena, int64_t after_id, int64_t through_id,
                              const MessageFilter *filter, Message **messages, size_t *count, Err *err)
{
    sqlite3_stmt *statement;
    Error error = prepare(db, MESSAGES_BETWEEN_SQL, sizeof MESSAGES_BETWEEN_SQL, &statement, err);
    if (error != ERR_OK) {
        return error;
    }
    bind_int(statement, ":after", after_id);
    bind_int(statement, ":through", through_id);
    bind_filter(arena, statement, filter);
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
