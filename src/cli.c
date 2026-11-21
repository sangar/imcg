#include "cli.h"

#include <string.h>
#include <time.h>

#include "mc/encoding/json.h"

enum { CHATS_DEFAULT_LIMIT = 20, HISTORY_DEFAULT_LIMIT = 50, DATE_LEN = 32 };

static bool parse_positive(const char *arg, int64_t *value)
{
    return str_parse_i64(S(arg), value) && *value > 0;
}

[[nodiscard]] static Error parse_number_flag(int argc, char **argv, int *i, int64_t *value, Err *err)
{
    const char *flag = argv[*i];
    if (*i + 1 >= argc) {
        return err_set(err, ERR_INVALID_ARGUMENT, "%s needs a number", flag);
    }
    *i += 1;
    if (!parse_positive(argv[*i], value)) {
        return err_set(err, ERR_INVALID_ARGUMENT, "%s must be a positive number, not '%s'", flag, argv[*i]);
    }
    return ERR_OK;
}

[[nodiscard]] static Error parse_command(const char *name, Options *options, Err *err)
{
    static const struct {
        const char *name;
        Command command;
        size_t limit;
    } COMMANDS[] = {
        { "chats", COMMAND_CHATS, CHATS_DEFAULT_LIMIT },
        { "history", COMMAND_HISTORY, HISTORY_DEFAULT_LIMIT },
        { "watch", COMMAND_WATCH, 0 },
        { "send", COMMAND_SEND, 0 },
    };
    for (size_t i = 0; i < sizeof COMMANDS / sizeof *COMMANDS; i++) {
        if (strcmp(name, COMMANDS[i].name) == 0) {
            *options = (Options){ .command = COMMANDS[i].command, .limit = COMMANDS[i].limit };
            return ERR_OK;
        }
    }
    return err_set(err, ERR_INVALID_ARGUMENT, "unknown command '%s'", name);
}

// parse_send reads "send <to> [<text>] [--file <path>]".
[[nodiscard]] static Error parse_send(int argc, char **argv, Options *options, Err *err)
{
    int i = 3;
    if (i < argc && strcmp(argv[i], "--file") != 0) {
        options->text = S(argv[i++]);
    }
    if (i + 1 < argc && strcmp(argv[i], "--file") == 0) {
        options->file = S(argv[i + 1]);
        i += 2;
    }
    if (argc < 3 || i != argc || (options->text.len == 0 && options->file.len == 0)) {
        return err_set(err, ERR_INVALID_ARGUMENT, "send needs a recipient and a text, --file <path> or both");
    }
    options->to = S(argv[2]);
    return ERR_OK;
}

Error cli_parse(int argc, char **argv, Options *options, Err *err)
{
    if (argc < 2) {
        *options = (Options){ .command = COMMAND_TUI };
        return ERR_OK;
    }
    Error error = parse_command(argv[1], options, err);
    if (error != ERR_OK) {
        return error;
    }
    if (options->command == COMMAND_SEND) {
        return parse_send(argc, argv, options, err);
    }
    bool takes_limit = options->command != COMMAND_WATCH;
    bool takes_chat_flag = options->command == COMMAND_WATCH;
    size_t positionals = 0;
    for (int i = 2; i < argc; i++) {
        const char *arg = argv[i];
        int64_t value = 0;
        if (strcmp(arg, "--json") == 0) {
            options->json = true;
        } else if (takes_limit && strcmp(arg, "--limit") == 0) {
            error = parse_number_flag(argc, argv, &i, &value, err);
            options->limit = (size_t)value;
        } else if (takes_chat_flag && strcmp(arg, "--chat-id") == 0) {
            error = parse_number_flag(argc, argv, &i, &value, err);
            options->chat_id = value;
        } else if (options->command == COMMAND_HISTORY && arg[0] != '-' && positionals == 0) {
            positionals++;
            if (!parse_positive(arg, &options->chat_id)) {
                return err_set(err, ERR_INVALID_ARGUMENT, "chat id must be a number from `imcg chats`, not '%s'", arg);
            }
        } else {
            return err_set(err, ERR_INVALID_ARGUMENT, "unexpected '%s'", arg);
        }
        if (error != ERR_OK) {
            return error;
        }
    }
    if (options->command == COMMAND_HISTORY && positionals == 0) {
        return err_set(err, ERR_INVALID_ARGUMENT, "history needs a chat id from `imcg chats`");
    }
    return ERR_OK;
}

static void append_date(StringBuilder *builder, int64_t unix_ms, bool utc)
{
    time_t seconds = (time_t)(unix_ms / 1000);
    struct tm parts;
    char date[DATE_LEN];
    if (utc) {
        gmtime_r(&seconds, &parts);
        strftime(date, sizeof date, "%Y-%m-%dT%H:%M:%SZ", &parts);
    } else {
        localtime_r(&seconds, &parts);
        strftime(date, sizeof date, "%Y-%m-%d %H:%M", &parts);
    }
    str_builder_append(builder, S(date));
}

String cli_format_chat(Arena *arena, const Chat *chat, bool json)
{
    StringBuilder line = str_builder_create(arena, 128);
    if (json) {
        str_builder_append_format(&line, "{\"id\":%lld,\"name\":", (long long)chat->id);
        json_append_quoted(&line, chat->name);
        str_builder_append(&line, S(",\"last_message_at\":\""));
        append_date(&line, chat->last_message_ms, true);
        str_builder_append_format(&line, "\",\"unread\":%zu}\n", chat->unread_count);
    } else {
        str_builder_append_format(&line, "%lld\t", (long long)chat->id);
        append_date(&line, chat->last_message_ms, false);
        str_builder_append_char(&line, '\t');
        str_builder_append(&line, chat->name);
        str_builder_append_char(&line, '\n');
    }
    return str_builder_finish(&line);
}

String cli_person(const Reaction *reaction)
{
    return reaction->from_me ? S("me") : reaction->sender_name.len > 0 ? reaction->sender_name : reaction->sender;
}

static void json_append_nullable(StringBuilder *builder, String s)
{
    if (s.len > 0) {
        json_append_quoted(builder, s);
    } else {
        str_builder_append(builder, S("null"));
    }
}

static const char *const EVENT_JSON[] = {
    [EVENT_NONE] = "null",
    [EVENT_LOCATION_STARTED] = "\"location_started\"",
    [EVENT_LOCATION_STOPPED] = "\"location_stopped\"",
    [EVENT_MEMBER_ADDED] = "\"member_added\"",
    [EVENT_MEMBER_REMOVED] = "\"member_removed\"",
    [EVENT_GROUP_RENAMED] = "\"group_renamed\"",
    [EVENT_GROUP_LEFT] = "\"group_left\"",
    [EVENT_GROUP_PHOTO_CHANGED] = "\"group_photo_changed\"",
    [EVENT_GROUP_PHOTO_REMOVED] = "\"group_photo_removed\"",
    [EVENT_AUDIO_KEPT] = "\"audio_kept\"",
    [EVENT_FACETIME] = "\"facetime\"",
};

String cli_format_message(Arena *arena, const Message *message, bool json, bool with_chat)
{
    StringBuilder line = str_builder_create(arena, 256);
    if (json) {
        str_builder_append_format(&line, "{\"id\":%lld,\"chat_id\":%lld,\"sent_at\":\"", (long long)message->id,
                                  (long long)message->chat_id);
        append_date(&line, message->sent_ms, true);
        str_builder_append_format(&line, "\",\"from_me\":%s,\"sender\":", message->from_me ? "true" : "false");
        json_append_nullable(&line, message->sender);
        str_builder_append(&line, S(",\"sender_name\":"));
        json_append_nullable(&line, message->sender_name);
        str_builder_append(&line, S(",\"text\":"));
        json_append_quoted(&line, message->text);
        str_builder_append(&line, S(",\"attachments\":["));
        for (size_t i = 0; i < message->attachment_count; i++) {
            str_builder_append(&line, i == 0 ? S("") : S(","));
            json_append_quoted(&line, message->attachments[i].path);
        }
        str_builder_append_format(&line, "],\"edited\":%s,\"unsent\":%s,\"reactions\":[",
                                  message->edited_ms != 0 ? "true" : "false", message->unsent_ms != 0 ? "true" : "false");
        for (size_t i = 0; i < message->reaction_count; i++) {
            const Reaction *reaction = &message->reactions[i];
            str_builder_append(&line, i == 0 ? S("{\"emoji\":") : S(",{\"emoji\":"));
            json_append_quoted(&line, reaction->emoji);
            str_builder_append(&line, S(",\"sender\":"));
            json_append_nullable(&line, reaction->sender);
            str_builder_append(&line, S(",\"sender_name\":"));
            json_append_nullable(&line, reaction->sender_name);
            str_builder_append(&line, S("}"));
        }
        str_builder_append(&line, S("],\"reaction\":"));
        json_append_nullable(&line, message->reaction);
        str_builder_append_format(&line, ",\"removed\":%s,\"read\":%s,\"event\":%s,\"member\":",
                                  message->removed ? "true" : "false", message->read ? "true" : "false",
                                  EVENT_JSON[message->event]);
        json_append_nullable(&line, message->member);
        str_builder_append(&line, S(",\"member_name\":"));
        json_append_nullable(&line, message->member_name);
        str_builder_append(&line, S(",\"group_title\":"));
        json_append_nullable(&line, message->group_title);
        str_builder_append(&line, S("}\n"));
        return str_builder_finish(&line);
    }
    if (with_chat) {
        str_builder_append_format(&line, "%lld\t", (long long)message->chat_id);
    }
    append_date(&line, message->sent_ms, false);
    str_builder_append_char(&line, '\t');
    Reaction sender = { .from_me = message->from_me, .sender = message->sender, .sender_name = message->sender_name };
    str_builder_append(&line, cli_person(&sender));
    str_builder_append_char(&line, '\t');
    str_builder_append(&line, cli_message_body(arena, message));
    str_builder_append_char(&line, '\n');
    return str_builder_finish(&line);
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

String cli_message_body(Arena *arena, const Message *message)
{
    if (message->reaction.len > 0) {
        return str_format(arena, "%s %.*s %s “%.*s”", message->removed ? "removed" : "reacted",
                          (int)message->reaction.len, message->reaction.data, message->removed ? "from" : "to",
                          (int)message->text.len, message->text.data);
    }
    if (message->event != EVENT_NONE) {
        return event_text(arena, message);
    }
    StringList parts = { 0 };
    if (message->unsent_ms != 0) {
        strlist_push(arena, &parts, S("(unsent)"));
    }
    if (message->text.len > 0) {
        strlist_push(arena, &parts, message->text);
    }
    for (size_t i = 0; i < message->attachment_count; i++) {
        strlist_push(arena, &parts, message->attachments[i].path);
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
        strlist_push(arena, &parts, str_builder_finish(&reactions));
    }
    return parts.count > 0 ? str_join(arena, parts, S(" ")) : S("(no text)");
}
