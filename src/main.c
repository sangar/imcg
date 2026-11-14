#include <stdio.h>

#include "mc/core/base.h"
#include "mc/platform/platform.h"

#include "chatdb/chatdb.c"
#include "cli.c"
#include "chatdb/contacts.c"
#include "send.c"
#include "typedstream.c"
#include "watch_cmd.c"
#include "tui.c"

static int fail(const Err *err)
{
    fprintf(stderr, "imcg: %s\n", err->msg);
    return 1;
}

static void print(String line)
{
    fwrite(line.data, 1, line.len, stdout);
}

// System Settings panes for the permissions imcg needs.
static const char FULL_DISK_ACCESS_PANE[] = "x-apple.systempreferences:com.apple.preference.security?Privacy_AllFiles";
static const char AUTOMATION_PANE[] = "x-apple.systempreferences:com.apple.preference.security?Privacy_Automation";

// open_settings shows pane so the missing permission is one click away.
static void open_settings(Arena *arena, const char *pane)
{
    StringList argv = { 0 };
    strlist_push(arena, &argv, S("/usr/bin/open"));
    strlist_push(arena, &argv, S(pane));
    ProcessResult result;
    (void)process_run_timeout(arena, argv, (String){ 0 }, SEND_TIMEOUT_MS, &result, nullptr);
}

static int print_chats(ChatDb *db, Arena *arena, const Contacts *contacts, const Options *options)
{
    Chat *chats;
    size_t count;
    Err err;
    if (contacts_chats(db, contacts, arena, options->limit, &chats, &count, &err) != ERR_OK) {
        return fail(&err);
    }
    for (size_t i = 0; i < count; i++) {
        print(cli_format_chat(arena, &chats[i], options->json));
    }
    return 0;
}

// find_chat is the chat, merged as `chats` lists it, that chat_id belongs to.
// An id no chat has stands alone, so history and watch still try it.
[[nodiscard]] static Error find_chat(ChatDb *db, Arena *arena, const Contacts *contacts, int64_t chat_id, Chat *chat,
                                     Err *err)
{
    Chat *chats;
    size_t count;
    Error error = contacts_chats(db, contacts, arena, CHATDB_ALL, &chats, &count, err);
    if (error != ERR_OK) {
        return error;
    }
    const Chat *found = contacts_chat_with_id(chats, count, chat_id);
    int64_t *alone = arena_push(arena, sizeof *alone);
    *alone = chat_id;
    *chat = found != nullptr ? *found : (Chat){ .id = chat_id, .ids = alone, .id_count = 1 };
    return ERR_OK;
}

static int print_history(ChatDb *db, Arena *arena, const Contacts *contacts, const Options *options)
{
    Message *messages;
    size_t count;
    Err err;
    Chat chat;
    if (find_chat(db, arena, contacts, options->chat_id, &chat, &err) != ERR_OK ||
        chatdb_history(db, arena, chat.ids, chat.id_count, options->limit, &messages, &count, &err) != ERR_OK) {
        return fail(&err);
    }
    for (size_t i = 0; i < count; i++) {
        contacts_name_people(contacts, arena, &messages[i]);
        print(cli_format_message(arena, &messages[i], options->json, false));
    }
    return 0;
}

// print_new_messages runs until interrupted.
static int print_new_messages(ChatDb *db, Arena *arena, const Contacts *contacts, const Options *options)
{
    MessageWatch watch;
    Err err;
    Chat *chats;
    size_t chat_count;
    Chat chat = { 0 };
    if (contacts_chats(db, contacts, arena, CHATDB_ALL, &chats, &chat_count, &err) != ERR_OK ||
        (options->chat_id != 0 && find_chat(db, arena, contacts, options->chat_id, &chat, &err) != ERR_OK) ||
        message_watch_open(db, chat.ids, chat.id_count, &watch, &err) != ERR_OK) {
        return fail(&err);
    }
    for (;;) {
        clock_sleep_ms(WATCH_POLL_MS);
        ArenaMark mark = arena_mark(arena);
        Message *messages;
        size_t count;
        if (message_watch_next(&watch, arena, &messages, &count, &err) != ERR_OK) {
            return fail(&err);
        }
        for (size_t i = 0; i < count; i++) {
            const Chat *merged = contacts_chat_with_id(chats, chat_count, messages[i].chat_id);
            messages[i].chat_id = merged != nullptr ? merged->id : messages[i].chat_id;
            contacts_name_people(contacts, arena, &messages[i]);
            print(cli_format_message(arena, &messages[i], options->json, options->chat_id == 0));
        }
        fflush(stdout);
        arena_release(mark);
    }
}

[[nodiscard]] static Error send_to_named_chat(Arena *arena, const Options *options, Err *err)
{
    ChatDb *db;
    Error error = chatdb_open(arena, chatdb_default_path(arena), &db, err);
    if (error != ERR_OK) {
        return error;
    }
    String guid;
    error = chatdb_chat_guid(db, arena, options->to, &guid, err);
    chatdb_close(db);
    if (error != ERR_OK) {
        return error;
    }
    return message_send_to_chat(arena, guid, options->send_kind, options->content, err);
}

// Sending to a handle needs no chat.db, so it works without Full Disk Access.
// A name is a named chat, and Messages would take it for a new handle.
static int send_message(const Options *options)
{
    Arena *arena = arena_create(0);
    Err err;
    Error error = recipient_is_handle(options->to) ? message_send(arena, options->to, options->send_kind, options->content, &err)
                                                   : send_to_named_chat(arena, options, &err);
    if (error != ERR_OK && str_contains(S(err.msg), S(AUTOMATION_HINT))) {
        open_settings(arena, AUTOMATION_PANE);
    }
    if (error != ERR_OK && str_contains(S(err.msg), S(FULL_DISK_ACCESS_HINT))) {
        open_settings(arena, FULL_DISK_ACCESS_PANE);
    }
    arena_destroy(arena);
    return error == ERR_OK ? 0 : fail(&err);
}

int main(int argc, char **argv)
{
    Options options;
    Err err;
    if (cli_parse(argc, argv, &options, &err) != ERR_OK) {
        fprintf(stderr, "imcg: %s\n%s", err.msg, CLI_USAGE);
        return 2;
    }
    if (options.command == COMMAND_SEND) {
        return send_message(&options);
    }
    Arena *arena = arena_create(0);
    ChatDb *db;
    if (chatdb_open(arena, chatdb_default_path(arena), &db, &err) != ERR_OK) {
        open_settings(arena, FULL_DISK_ACCESS_PANE);
        arena_destroy(arena);
        return fail(&err);
    }
    Contacts *contacts = contacts_load(arena, contacts_default_dir(arena));
    if (options.command == COMMAND_TUI) {
        Error error = tui_run(db, contacts, &err);
        chatdb_close(db);
        arena_destroy(arena);
        return error == ERR_OK ? 0 : fail(&err);
    }
    int status = options.command == COMMAND_CHATS     ? print_chats(db, arena, contacts, &options)
                 : options.command == COMMAND_HISTORY ? print_history(db, arena, contacts, &options)
                                                      : print_new_messages(db, arena, contacts, &options);
    chatdb_close(db);
    arena_destroy(arena);
    return status;
}
