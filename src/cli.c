#include "cli.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "mc/encoding/json.h"
#include "watch_cmd.h"

enum { CHATS_DEFAULT_LIMIT = 20, HISTORY_DEFAULT_LIMIT = 50, DATE_LEN = 40 };

// Flag is one flag a command can take.
typedef enum Flag : uint32_t {
    FLAG_JSON = 1u << 0,
    FLAG_DB = 1u << 1,
    FLAG_NO_CONTACTS = 1u << 2,
    FLAG_LIMIT = 1u << 3,
    FLAG_UNREAD_ONLY = 1u << 4,
    FLAG_CHAT_ID = 1u << 5,
    FLAG_PARTICIPANTS = 1u << 6,
    FLAG_START = 1u << 7,
    FLAG_END = 1u << 8,
    FLAG_ATTACHMENTS = 1u << 9,
    FLAG_REACTIONS = 1u << 10,
    FLAG_SINCE_ROWID = 1u << 11,
    FLAG_DEBOUNCE = 1u << 12,
    FLAG_TO = 1u << 13,
    FLAG_CHAT_IDENTIFIER = 1u << 14,
    FLAG_CHAT_GUID = 1u << 15,
    FLAG_TEXT = 1u << 16,
    FLAG_FILE = 1u << 17,
    FLAG_SERVICE = 1u << 18,
} Flag;

static const struct {
    const char *name;
    Flag flag;
} FLAGS[] = {
    { "--json", FLAG_JSON },
    { "--db", FLAG_DB },
    { "--no-contacts", FLAG_NO_CONTACTS },
    { "--limit", FLAG_LIMIT },
    { "--unread-only", FLAG_UNREAD_ONLY },
    { "--chat-id", FLAG_CHAT_ID },
    { "--participants", FLAG_PARTICIPANTS },
    { "--start", FLAG_START },
    { "--end", FLAG_END },
    { "--attachments", FLAG_ATTACHMENTS },
    { "--reactions", FLAG_REACTIONS },
    { "--since-rowid", FLAG_SINCE_ROWID },
    { "--debounce", FLAG_DEBOUNCE },
    { "--to", FLAG_TO },
    { "--chat-identifier", FLAG_CHAT_IDENTIFIER },
    { "--chat-guid", FLAG_CHAT_GUID },
    { "--text", FLAG_TEXT },
    { "--file", FLAG_FILE },
    { "--service", FLAG_SERVICE },
};

static const uint32_t READ_FLAGS = FLAG_JSON | FLAG_DB | FLAG_NO_CONTACTS;
static const uint32_t MESSAGE_FLAGS = FLAG_CHAT_ID | FLAG_PARTICIPANTS | FLAG_START | FLAG_END | FLAG_ATTACHMENTS;

static const struct {
    const char *name;
    Command command;
    size_t limit;
    uint32_t flags;
} COMMANDS[] = {
    { "chats", COMMAND_CHATS, CHATS_DEFAULT_LIMIT, READ_FLAGS | FLAG_LIMIT | FLAG_UNREAD_ONLY },
    { "history", COMMAND_HISTORY, HISTORY_DEFAULT_LIMIT, READ_FLAGS | MESSAGE_FLAGS | FLAG_LIMIT },
    { "watch", COMMAND_WATCH, 0, READ_FLAGS | MESSAGE_FLAGS | FLAG_REACTIONS | FLAG_SINCE_ROWID | FLAG_DEBOUNCE },
    { "send", COMMAND_SEND, 0,
      FLAG_JSON | FLAG_DB | FLAG_TO | FLAG_CHAT_ID | FLAG_CHAT_IDENTIFIER | FLAG_CHAT_GUID | FLAG_TEXT | FLAG_FILE |
          FLAG_SERVICE },
};

static Flag flag_named(const char *name, uint32_t allowed)
{
    for (size_t i = 0; i < sizeof FLAGS / sizeof *FLAGS; i++) {
        if (strcmp(name, FLAGS[i].name) == 0 && (FLAGS[i].flag & allowed) != 0) {
            return FLAGS[i].flag;
        }
    }
    return 0;
}

static bool parse_positive(const char *arg, int64_t *value)
{
    return str_parse_i64(S(arg), value) && *value > 0;
}

static bool parse_digits(const char *text, int count, int *value)
{
    *value = 0;
    for (int i = 0; i < count; i++) {
        if (text[i] < '0' || text[i] > '9') {
            return false;
        }
        *value = *value * 10 + (text[i] - '0');
    }
    return true;
}

bool cli_parse_time(String text, int64_t *unix_ms)
{
    char buffer[DATE_LEN];
    if (text.len < sizeof "2006-01-02T15:04:05Z" - 1 || text.len >= sizeof buffer) {
        return false;
    }
    memcpy(buffer, text.data, text.len);
    buffer[text.len] = '\0';
    const char *p = buffer;
    struct tm parts = { 0 };
    int year, month, day, hour, minute, second;
    if (!parse_digits(p, 4, &year) || p[4] != '-' || !parse_digits(p + 5, 2, &month) || p[7] != '-' ||
        !parse_digits(p + 8, 2, &day) || (p[10] != 'T' && p[10] != 't') || !parse_digits(p + 11, 2, &hour) ||
        p[13] != ':' || !parse_digits(p + 14, 2, &minute) || p[16] != ':' || !parse_digits(p + 17, 2, &second) ||
        year < CLI_MIN_YEAR || year > CLI_MAX_YEAR || month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 ||
        minute > 59 || second > 59) {
        return false;
    }
    p += 19;
    int64_t ms = 0;
    if (*p == '.') {
        p++;
        int digits = 0;
        for (; *p >= '0' && *p <= '9'; p++, digits++) {
            if (digits < 3) {
                ms = ms * 10 + (*p - '0');
            }
        }
        if (digits == 0) {
            return false;
        }
        for (; digits < 3; digits++) {
            ms *= 10;
        }
    }
    int offset_minutes = 0;
    if ((*p == 'Z' || *p == 'z') && p[1] == '\0') {
        offset_minutes = 0;
    } else if ((*p == '+' || *p == '-') && strlen(p) == 6 && p[3] == ':') {
        int offset_hours, offset_mins;
        if (!parse_digits(p + 1, 2, &offset_hours) || !parse_digits(p + 4, 2, &offset_mins) || offset_hours > 23 ||
            offset_mins > 59) {
            return false;
        }
        offset_minutes = (offset_hours * 60 + offset_mins) * (*p == '-' ? -1 : 1);
    } else {
        return false;
    }
    parts.tm_year = year - 1900;
    parts.tm_mon = month - 1;
    parts.tm_mday = day;
    parts.tm_hour = hour;
    parts.tm_min = minute;
    parts.tm_sec = second;
    time_t local = timegm(&parts);
    struct tm back;
    gmtime_r(&local, &back);
    if (back.tm_mday != day) {
        return false;
    }
    int64_t seconds = (int64_t)local - (int64_t)offset_minutes * 60;
    *unix_ms = seconds * 1000 + ms;
    return true;
}

bool cli_parse_duration(String text, int64_t *ms)
{
    static const struct {
        const char *unit;
        double ms;
    } UNITS[] = { { "ms", 1 }, { "s", 1000 }, { "m", 60000 }, { "h", 3600000 } };
    static const double MAX_MS = 86400000.0 * 365;
    char buffer[64];
    if (text.len == 0 || text.len >= sizeof buffer) {
        return false;
    }
    memcpy(buffer, text.data, text.len);
    buffer[text.len] = '\0';
    char *end;
    double total = strtod(buffer, &end) * 1000;
    if (*end != '\0') {
        total = 0;
        for (const char *p = buffer; *p != '\0';) {
            if (*p < '0' || *p > '9') {
                return false;
            }
            double amount = strtod(p, &end);
            size_t unit = 0;
            while (unit < sizeof UNITS / sizeof *UNITS && strncmp(end, UNITS[unit].unit, strlen(UNITS[unit].unit)) != 0) {
                unit++;
            }
            if (unit == sizeof UNITS / sizeof *UNITS) {
                return false;
            }
            total += amount * UNITS[unit].ms;
            p = end + strlen(UNITS[unit].unit);
        }
    }
    if (buffer[0] < '0' || buffer[0] > '9' || !(total <= MAX_MS)) {
        return false;
    }
    *ms = (int64_t)total;
    return true;
}

// parse_value checks the value of flag, the argument after it.
[[nodiscard]] static Error parse_value(Flag flag, const char *name, const char *value, Options *options, Err *err)
{
    int64_t number = 0;
    switch (flag) {
    case FLAG_LIMIT:
    case FLAG_CHAT_ID:
    case FLAG_SINCE_ROWID:
        if (!parse_positive(value, &number)) {
            return err_set(err, ERR_INVALID_ARGUMENT, "%s must be a positive number, not '%s'", name, value);
        }
        if (flag == FLAG_LIMIT) {
            options->limit = (size_t)number;
        } else if (flag == FLAG_CHAT_ID) {
            options->chat_id = number;
        } else {
            options->since_rowid = number;
        }
        return ERR_OK;
    case FLAG_START:
    case FLAG_END:
        if (!cli_parse_time(S(value), flag == FLAG_START ? &options->start_ms : &options->end_ms)) {
            return err_set(err, ERR_INVALID_ARGUMENT, "%s must be an ISO 8601 time such as 2026-11-21T10:00:00Z, not '%s'",
                           name, value);
        }
        return ERR_OK;
    case FLAG_DEBOUNCE:
        if (!cli_parse_duration(S(value), &options->poll_ms)) {
            return err_set(err, ERR_INVALID_ARGUMENT, "%s must be a duration such as 250ms, not '%s'", name, value);
        }
        return ERR_OK;
    case FLAG_SERVICE:
        if (strcmp(value, "auto") == 0 || strcmp(value, "imessage") == 0 || strcmp(value, "sms") == 0) {
            options->service = value[0] == 'a' ? SERVICE_AUTO : value[0] == 'i' ? SERVICE_IMESSAGE : SERVICE_SMS;
            return ERR_OK;
        }
        return err_set(err, ERR_INVALID_ARGUMENT, "%s must be imessage, sms or auto, not '%s'", name, value);
    case FLAG_DB:
        options->db = S(value);
        return ERR_OK;
    case FLAG_TO:
        options->to = S(value);
        return ERR_OK;
    case FLAG_CHAT_IDENTIFIER:
        options->chat_identifier = S(value);
        return ERR_OK;
    case FLAG_CHAT_GUID:
        options->chat_guid = S(value);
        return ERR_OK;
    case FLAG_TEXT:
        options->text = S(value);
        return ERR_OK;
    case FLAG_FILE:
        options->file = S(value);
        return ERR_OK;
    default:
        return ERR_OK;
    }
}

static bool flag_takes_value(Flag flag)
{
    return (flag & (FLAG_JSON | FLAG_NO_CONTACTS | FLAG_UNREAD_ONLY | FLAG_ATTACHMENTS | FLAG_REACTIONS |
                    FLAG_PARTICIPANTS)) == 0;
}

static void set_switch(Flag flag, Options *options)
{
    options->json |= flag == FLAG_JSON;
    options->no_contacts |= flag == FLAG_NO_CONTACTS;
    options->unread_only |= flag == FLAG_UNREAD_ONLY;
    options->attachments |= flag == FLAG_ATTACHMENTS;
    options->reactions |= flag == FLAG_REACTIONS;
}

// add_participants appends handles to those of an earlier --participants.
[[nodiscard]] static Error add_participants(char **handles, size_t count, Options *options, Err *err)
{
    if (count > CLI_MAX_PARTICIPANTS - options->participant_count) {
        return err_set(err, ERR_INVALID_ARGUMENT, "--participants takes up to %d handles", CLI_MAX_PARTICIPANTS);
    }
    for (size_t i = 0; i < count; i++) {
        options->participants[options->participant_count++] = handles[i];
    }
    return ERR_OK;
}

// send_positionals takes imcg's own "send <to> [<text>]" and gives the index
// of the first argument left.
static int send_positionals(int argc, char **argv, uint32_t allowed, Options *options)
{
    int i = 2;
    if (i < argc && flag_named(argv[i], allowed) == 0) {
        options->to = S(argv[i++]);
        if (i < argc && flag_named(argv[i], allowed) == 0) {
            options->text = S(argv[i++]);
        }
    }
    return i;
}

// parse_chat_id takes imcg's own "history <chat-id>", anywhere among the flags.
[[nodiscard]] static Error parse_chat_id(const char *arg, bool *taken, Options *options, Err *err)
{
    if (*taken || arg[0] == '-') {
        return err_set(err, ERR_INVALID_ARGUMENT, "unexpected '%s'", arg);
    }
    *taken = true;
    if (!parse_positive(arg, &options->chat_id)) {
        return err_set(err, ERR_INVALID_ARGUMENT, "chat id must be a number from `imcg chats`, not '%s'", arg);
    }
    return ERR_OK;
}

[[nodiscard]] static Error check_send(const Options *options, Err *err)
{
    int targets = (options->to.len > 0) + (options->chat_id != 0) + (options->chat_identifier.len > 0) +
                  (options->chat_guid.len > 0);
    if (targets != 1) {
        return err_set(err, ERR_INVALID_ARGUMENT,
                       "send needs one of a recipient, --to, --chat-id, --chat-identifier or --chat-guid");
    }
    if (options->text.len == 0 && options->file.len == 0) {
        return err_set(err, ERR_INVALID_ARGUMENT, "send needs a text, --file <path> or both");
    }
    return ERR_OK;
}

Error cli_parse(int argc, char **argv, Options *options, Err *err)
{
    *options = (Options){ .command = COMMAND_TUI, .poll_ms = WATCH_POLL_MS };
    if (argc < 2) {
        return ERR_OK;
    }
    size_t found = sizeof COMMANDS / sizeof *COMMANDS;
    for (size_t i = 0; i < sizeof COMMANDS / sizeof *COMMANDS; i++) {
        if (strcmp(argv[1], COMMANDS[i].name) == 0) {
            found = i;
        }
    }
    if (found == sizeof COMMANDS / sizeof *COMMANDS) {
        return err_set(err, ERR_INVALID_ARGUMENT, "unknown command '%s'", argv[1]);
    }
    options->command = COMMANDS[found].command;
    options->limit = COMMANDS[found].limit;
    uint32_t allowed = COMMANDS[found].flags;
    bool chat_id_taken = false;
    Error error = ERR_OK;
    for (int i = options->command == COMMAND_SEND ? send_positionals(argc, argv, allowed, options) : 2;
         error == ERR_OK && i < argc; i++) {
        Flag flag = flag_named(argv[i], allowed);
        if (flag == 0 && options->command == COMMAND_HISTORY) {
            error = parse_chat_id(argv[i], &chat_id_taken, options, err);
        } else if (flag == 0) {
            return err_set(err, ERR_INVALID_ARGUMENT, "unexpected '%s'", argv[i]);
        } else if (flag == FLAG_PARTICIPANTS) {
            int first = i + 1;
            while (i + 1 < argc && argv[i + 1][0] != '-') {
                i++;
            }
            if (i < first) {
                return err_set(err, ERR_INVALID_ARGUMENT, "--participants needs a handle");
            }
            error = add_participants(&argv[first], (size_t)(i + 1 - first), options, err);
        } else if (flag_takes_value(flag)) {
            if (i + 1 >= argc) {
                return err_set(err, ERR_INVALID_ARGUMENT, "%s needs a value", argv[i]);
            }
            error = parse_value(flag, argv[i], argv[i + 1], options, err);
            i++;
        } else {
            set_switch(flag, options);
        }
    }
    if (error != ERR_OK) {
        return error;
    }
    if (options->command == COMMAND_HISTORY && options->chat_id == 0) {
        return err_set(err, ERR_INVALID_ARGUMENT, "history needs a chat id from `imcg chats`");
    }
    return options->command == COMMAND_SEND ? check_send(options, err) : ERR_OK;
}

static String event_text(Arena *arena, const Message *message);

// append_time gives unix_ms as imsg does, in UTC with milliseconds.
static void append_time(StringBuilder *builder, int64_t unix_ms)
{
    time_t seconds = (time_t)(unix_ms / 1000);
    struct tm parts;
    char date[DATE_LEN];
    gmtime_r(&seconds, &parts);
    strftime(date, sizeof date, "%Y-%m-%dT%H:%M:%S", &parts);
    str_builder_append_format(builder, "%s.%03lldZ", date, (long long)(unix_ms % 1000));
}

// JsonObject writes one JSON object, leaving out strings that are empty, as
// imsg does.
typedef struct JsonObject {
    StringBuilder *builder;
    bool started;
} JsonObject;

static void json_key(JsonObject *object, const char *key)
{
    str_builder_append_format(object->builder, "%s\"%s\":", object->started ? "," : "{", key);
    object->started = true;
}

static void json_string(JsonObject *object, const char *key, String value)
{
    if (value.len > 0) {
        json_key(object, key);
        json_append_quoted(object->builder, value);
    }
}

static void json_string_always(JsonObject *object, const char *key, String value)
{
    json_key(object, key);
    json_append_quoted(object->builder, value);
}

static void json_int(JsonObject *object, const char *key, int64_t value)
{
    json_key(object, key);
    str_builder_append_format(object->builder, "%lld", (long long)value);
}

static void json_bool(JsonObject *object, const char *key, bool value)
{
    json_key(object, key);
    str_builder_append(object->builder, value ? S("true") : S("false"));
}

static void json_time(JsonObject *object, const char *key, int64_t unix_ms)
{
    if (unix_ms != 0) {
        json_key(object, key);
        str_builder_append_char(object->builder, '"');
        append_time(object->builder, unix_ms);
        str_builder_append_char(object->builder, '"');
    }
}

static void json_strings(JsonObject *object, const char *key, StringList values)
{
    json_key(object, key);
    str_builder_append_char(object->builder, '[');
    for (size_t i = 0; i < values.count; i++) {
        str_builder_append(object->builder, i == 0 ? S("") : S(","));
        json_append_quoted(object->builder, values.items[i]);
    }
    str_builder_append_char(object->builder, ']');
}

static void json_end(JsonObject *object)
{
    str_builder_append(object->builder, object->started ? S("}") : S("{}"));
}

// chat_contact_name is the contact name contacts gave a 1:1 chat, or empty.
static String chat_contact_name(const Chat *chat)
{
    return chat->named || chat_is_group(chat) || str_equal(chat->name, chat->identifier) ? (String){ 0 } : chat->name;
}

// chat_raw_name is imsg's name for a chat: its display name, else its identifier.
static String chat_raw_name(const Chat *chat)
{
    return chat->named ? chat->name : chat->identifier;
}

static bool is_c1_control(String text, size_t i)
{
    return (unsigned char)text.data[i] == 0xC2 && i + 1 < text.len && (unsigned char)text.data[i + 1] >= 0x80 &&
           (unsigned char)text.data[i + 1] <= 0x9F;
}

static bool is_c0_control(unsigned char byte)
{
    return (byte < 0x20 && byte != '\n' && byte != '\t') || byte == 0x7F;
}

String cli_printable(Arena *arena, String text)
{
    size_t i = 0;
    while (i < text.len && !is_c0_control((unsigned char)text.data[i]) && !is_c1_control(text, i)) {
        i++;
    }
    if (i == text.len) {
        return text;
    }
    StringBuilder shown = str_builder_create(arena, text.len + 16);
    str_builder_append(&shown, str_slice(text, 0, i));
    for (; i < text.len; i++) {
        unsigned char byte = (unsigned char)text.data[i];
        if (is_c0_control(byte)) {
            str_builder_append_char(&shown, '^');
            str_builder_append_char(&shown, (char)(byte ^ 0x40));
        } else if (is_c1_control(text, i)) {
            str_builder_append(&shown, S("�"));
            i++;
        } else {
            str_builder_append_char(&shown, (char)byte);
        }
    }
    return str_builder_finish(&shown);
}

String cli_format_chat(Arena *arena, const Chat *chat, bool json)
{
    StringBuilder line = str_builder_create(arena, 256);
    if (!json) {
        str_builder_append_format(&line, "[%lld] %.*s (%.*s) last=", (long long)chat->id, (int)chat->name.len,
                                  chat->name.data, (int)chat->identifier.len, chat->identifier.data);
        append_time(&line, chat->last_message_ms);
        str_builder_append_char(&line, '\n');
        return cli_printable(arena, str_builder_finish(&line));
    }
    JsonObject object = { .builder = &line };
    json_int(&object, "id", chat->id);
    json_string_always(&object, "name", chat_raw_name(chat));
    json_string_always(&object, "identifier", chat->identifier);
    json_string_always(&object, "service", chat->service);
    json_time(&object, "last_message_at", chat->last_message_ms);
    json_string(&object, "guid", chat->guid);
    json_string_always(&object, "display_name", chat->named ? chat->name : (String){ 0 });
    json_string(&object, "contact_name", chat_contact_name(chat));
    json_bool(&object, "is_group", chat_is_group(chat));
    json_strings(&object, "participants", chat->participants);
    json_string(&object, "account_id", chat->account_id);
    json_string(&object, "account_login", chat->account_login);
    json_string(&object, "last_addressed_handle", chat->last_addressed_handle);
    json_int(&object, "unread_count", (int64_t)chat->unread_count);
    json_end(&object);
    str_builder_append_char(&line, '\n');
    return str_builder_finish(&line);
}

String cli_person(const Reaction *reaction)
{
    return reaction->from_me ? S("me") : reaction->sender_name.len > 0 ? reaction->sender_name : reaction->sender;
}

static const char *const EVENT_NAME[] = {
    [EVENT_NONE] = "",
    [EVENT_LOCATION_STARTED] = "location_started",
    [EVENT_LOCATION_STOPPED] = "location_stopped",
    [EVENT_MEMBER_ADDED] = "member_added",
    [EVENT_MEMBER_REMOVED] = "member_removed",
    [EVENT_GROUP_RENAMED] = "group_renamed",
    [EVENT_GROUP_LEFT] = "group_left",
    [EVENT_GROUP_PHOTO_CHANGED] = "group_photo_changed",
    [EVENT_GROUP_PHOTO_REMOVED] = "group_photo_removed",
    [EVENT_AUDIO_KEPT] = "audio_kept",
    [EVENT_FACETIME] = "facetime",
};

// message_sender is the handle imsg gives as sender: for one of yours, the
// handle Messages sent it from.
static String message_sender(const Message *message)
{
    return message->from_me || message->sender.len == 0 ? message->destination_caller_id : message->sender;
}

static void json_attachment(StringBuilder *line, const Attachment *attachment)
{
    JsonObject object = { .builder = line };
    json_string_always(&object, "filename", attachment->filename);
    json_string_always(&object, "transfer_name", attachment->transfer_name);
    json_string_always(&object, "uti", attachment->uti);
    json_string_always(&object, "mime_type", attachment->mime_type);
    json_int(&object, "total_bytes", attachment->total_bytes);
    json_bool(&object, "is_sticker", attachment->is_sticker);
    json_string_always(&object, "original_path", attachment->path);
    json_bool(&object, "missing", attachment->missing);
    json_end(&object);
}

static void json_reaction(StringBuilder *line, const Reaction *reaction)
{
    JsonObject object = { .builder = line };
    json_int(&object, "id", reaction->id);
    json_string_always(&object, "type", reaction->type);
    json_string_always(&object, "emoji", reaction->emoji);
    json_string_always(&object, "sender", reaction->sender);
    json_string(&object, "sender_name", reaction->from_me ? (String){ 0 } : reaction->sender_name);
    json_bool(&object, "is_from_me", reaction->from_me);
    json_time(&object, "created_at", reaction->sent_ms);
    json_end(&object);
}

static String format_message_json(Arena *arena, const Message *message, const Chat *chat)
{
    StringBuilder line = str_builder_create(arena, 512);
    JsonObject object = { .builder = &line };
    bool unsent = message->unsent_ms != 0;
    json_int(&object, "id", message->id);
    json_int(&object, "chat_id", chat->id);
    json_string(&object, "chat_identifier", chat->identifier);
    json_string(&object, "chat_guid", chat->guid);
    json_string(&object, "chat_name", chat_raw_name(chat));
    json_strings(&object, "participants", chat->participants);
    json_bool(&object, "is_group", chat_is_group(chat));
    json_string_always(&object, "guid", message->guid);
    json_string(&object, "reply_to_guid", message->thread_originator_guid);
    json_string(&object, "thread_originator_guid", message->thread_originator_guid);
    json_string(&object, "destination_caller_id", message->destination_caller_id);
    json_string_always(&object, "sender", message_sender(message));
    json_string(&object, "sender_name", message->from_me ? (String){ 0 } : message->sender_name);
    json_bool(&object, "is_from_me", message->from_me);
    json_string_always(&object, "text", unsent ? (String){ 0 } : message->text);
    json_time(&object, "created_at", message->sent_ms);
    json_key(&object, "attachments");
    str_builder_append_char(&line, '[');
    for (size_t i = 0; !unsent && i < message->attachment_count; i++) {
        str_builder_append(&line, i == 0 ? S("") : S(","));
        json_attachment(&line, &message->attachments[i]);
    }
    str_builder_append(&line, S("]"));
    json_key(&object, "reactions");
    str_builder_append_char(&line, '[');
    for (size_t i = 0; !unsent && i < message->reaction_count; i++) {
        str_builder_append(&line, i == 0 ? S("") : S(","));
        json_reaction(&line, &message->reactions[i]);
    }
    str_builder_append(&line, S("]"));
    if (!message->from_me) {
        json_bool(&object, "is_read", message->read);
        json_time(&object, "date_read", message->read ? message->read_ms : 0);
    }
    json_time(&object, "edited_at", message->edited_ms);
    json_time(&object, "unsent_at", message->unsent_ms);
    if (message->reaction.len > 0) {
        json_bool(&object, "is_reaction", true);
        json_string_always(&object, "reaction_type", message->reaction_type);
        json_string(&object, "reaction_emoji", message->reaction);
        json_bool(&object, "is_reaction_add", !message->removed);
        json_string_always(&object, "reacted_to_guid", message->reacted_to_guid);
    }
    json_string(&object, "event", S(EVENT_NAME[message->event]));
    json_string(&object, "member", message->member);
    json_string(&object, "member_name", message->member_name);
    json_string(&object, "group_title", message->group_title);
    json_end(&object);
    str_builder_append_char(&line, '\n');
    return str_builder_finish(&line);
}

static String attachment_name(const Attachment *attachment)
{
    return attachment->transfer_name.len > 0 ? attachment->transfer_name
         : attachment->filename.len > 0      ? attachment->filename
                                             : S("(unknown)");
}

static String format_message_text(Arena *arena, const Message *message, bool attachments)
{
    StringBuilder line = str_builder_create(arena, 256);
    append_time(&line, message->sent_ms);
    str_builder_append(&line, message->from_me ? S(" [sent] ") : S(" [recv] "));
    str_builder_append(&line, message->from_me || message->sender_name.len == 0 ? message_sender(message)
                                                                                 : message->sender_name);
    if (message->reaction.len > 0) {
        str_builder_append_format(&line, " %s %.*s reaction to %.*s\n", message->removed ? "removed" : "added",
                                  (int)message->reaction.len, message->reaction.data,
                                  (int)message->reacted_to_guid.len, message->reacted_to_guid.data);
        return str_builder_finish(&line);
    }
    String content = message->event != EVENT_NONE ? event_text(arena, message) : message->text;
    str_builder_append(&line, S(": "));
    if (message->unsent_ms != 0) {
        str_builder_append(&line, S("[unsent]"));
    } else {
        str_builder_append(&line, message->edited_ms != 0 ? S("[edited] ") : S(""));
        str_builder_append(&line, content);
    }
    str_builder_append_char(&line, '\n');
    if (message->attachment_count > 0 && message->unsent_ms == 0 && !attachments) {
        str_builder_append_format(&line, "  (%zu attachment%s)\n", message->attachment_count,
                                  message->attachment_count == 1 ? "" : "s");
    }
    for (size_t i = 0; attachments && message->unsent_ms == 0 && i < message->attachment_count; i++) {
        const Attachment *attachment = &message->attachments[i];
        String name = attachment_name(attachment);
        str_builder_append_format(&line, "  attachment: name=%.*s mime=%.*s missing=%s path=%.*s\n", (int)name.len,
                                  name.data, (int)attachment->mime_type.len, attachment->mime_type.data,
                                  attachment->missing ? "true" : "false", (int)attachment->path.len,
                                  attachment->path.data);
    }
    return str_builder_finish(&line);
}

String cli_format_message(Arena *arena, const Message *message, const Chat *chat, bool json, bool attachments)
{
    return json ? format_message_json(arena, message, chat)
                : cli_printable(arena, format_message_text(arena, message, attachments));
}

static String event_text(Arena *arena, const Message *message)
{
    Reaction member = { .sender = message->member, .sender_name = message->member_name };
    String who = cli_person(&member);
    switch (message->event) {
    case EVENT_LOCATION_STARTED:
        return S("started sharing location");
    case EVENT_LOCATION_STOPPED:
        return S("stopped sharing location");
    case EVENT_MEMBER_ADDED:
        return str_format(arena, "added %.*s to the group", (int)who.len, who.data);
    case EVENT_MEMBER_REMOVED:
        return str_format(arena, "removed %.*s from the group", (int)who.len, who.data);
    case EVENT_GROUP_RENAMED:
        return str_format(arena, "named the group “%.*s”", (int)message->group_title.len, message->group_title.data);
    case EVENT_GROUP_LEFT:
        return S("left the group");
    case EVENT_GROUP_PHOTO_CHANGED:
        return S("changed the group photo");
    case EVENT_GROUP_PHOTO_REMOVED:
        return S("removed the group photo");
    case EVENT_AUDIO_KEPT:
        return S("kept an audio message");
    case EVENT_FACETIME:
        return S("FaceTime call");
    case EVENT_NONE:
        break;
    }
    return S("");
}

// Messages keeps a link preview's title and picture in a file of its own
// format ending in this; the link itself is in the text.
static const char LINK_PREVIEW_SUFFIX[] = ".pluginPayloadAttachment";
// Punctuation that ends a sentence rather than the URL before it.
static const char URL_TRAILERS[] = ".,;:!?)]}'\"";

// hyperlink is text as an OSC 8 hyperlink to uri.
static String hyperlink(Arena *arena, String uri, String text)
{
    return str_format(arena, "\x1b]8;;%.*s\x1b\\%.*s\x1b]8;;\x1b\\", (int)uri.len, uri.data, (int)text.len, text.data);
}

static bool is_space(char c)
{
    return c == ' ' || c == '\n' || c == '\t';
}

// url_start is where the first http or https URL in text starts, or text.len.
static size_t url_start(String text)
{
    size_t start = text.len;
    size_t at;
    if (str_find(text, S("http://"), &at)) {
        start = at;
    }
    if (str_find(text, S("https://"), &at) && at < start) {
        start = at;
    }
    return start;
}

// linked_urls is text with each http and https URL in it a hyperlink to itself.
static String linked_urls(Arena *arena, String text)
{
    StringBuilder out = str_builder_create(arena, text.len + 64);
    for (size_t start = url_start(text); start < text.len; start = url_start(text)) {
        size_t end = start;
        while (end < text.len && !is_space(text.data[end])) {
            end++;
        }
        while (memchr(URL_TRAILERS, text.data[end - 1], sizeof URL_TRAILERS - 1) != nullptr) {
            end--;
        }
        String url = str_slice(text, start, end);
        str_builder_append(&out, str_slice(text, 0, start));
        str_builder_append(&out, hyperlink(arena, url, url));
        text = str_slice(text, end, text.len);
    }
    str_builder_append(&out, text);
    return str_builder_finish(&out);
}

// attachment_link is an attachment's name, linked to its file when that is on disk.
static String attachment_link(Arena *arena, const Attachment *attachment)
{
    String name = cli_printable(arena, attachment_name(attachment));
    if (attachment->missing) {
        return name;
    }
    return hyperlink(arena, str_concat(arena, S("file://"), str_percent_encode(arena, attachment->path, true)), name);
}

String cli_message_body(Arena *arena, const Message *message)
{
    if (message->reaction.len > 0) {
        return cli_printable(arena, str_format(arena, "%s %.*s %s “%.*s”", message->removed ? "removed" : "reacted",
                                               (int)message->reaction.len, message->reaction.data,
                                               message->removed ? "from" : "to", (int)message->reacted_to_text.len,
                                               message->reacted_to_text.data));
    }
    if (message->event != EVENT_NONE) {
        return cli_printable(arena, event_text(arena, message));
    }
    StringList parts = { 0 };
    if (message->unsent_ms != 0) {
        strlist_push(arena, &parts, S("(unsent)"));
    }
    if (message->text.len > 0) {
        strlist_push(arena, &parts, linked_urls(arena, cli_printable(arena, message->text)));
    }
    for (size_t i = 0; i < message->attachment_count; i++) {
        const Attachment *attachment = &message->attachments[i];
        if (!str_ends_with(attachment->path, S(LINK_PREVIEW_SUFFIX))) {
            strlist_push(arena, &parts, attachment_link(arena, attachment));
        }
    }
    if (message->edited_ms != 0 && message->unsent_ms == 0) {
        strlist_push(arena, &parts, S("(edited)"));
    }
    if (message->reaction_count > 0) {
        StringBuilder reactions = str_builder_create(arena, 64);
        for (size_t i = 0; i < message->reaction_count; i++) {
            str_builder_append(&reactions, i == 0 ? S("[") : S(", "));
            str_builder_append(&reactions, message->reactions[i].emoji);
            str_builder_append_char(&reactions, ' ');
            str_builder_append(&reactions, cli_person(&message->reactions[i]));
        }
        str_builder_append_char(&reactions, ']');
        strlist_push(arena, &parts, cli_printable(arena, str_builder_finish(&reactions)));
    }
    return parts.count > 0 ? str_join(arena, parts, S(" ")) : S("(no text)");
}
