#include <stdio.h>

#include "mc/core/base.h"
#include "mc/platform/platform.h"

#include "chatdb/chatdb.c"
#include "cli.c"
#include "chatdb/contacts.c"
#include "send.c"
#include "typedstream.c"
#include "watch_cmd.c"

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

static void name_people(const Contacts *contacts, Arena *arena, Message *message)
{
    message->sender_name = contacts_name(contacts, arena, message->sender);
    for (size_t i = 0; i < message->reaction_count; i++) {
        message->reactions[i].sender_name = contacts_name(contacts, arena, message->reactions[i].sender);
    }
}

static int print_chats(ChatDb *db, Arena *arena, const Contacts *contacts, const Options *options)
{
    Chat *chats;
    size_t count;
    Err err;
    if (chatdb_chats(db, arena, options->limit, &chats, &count, &err) != ERR_OK) {
        return fail(&err);
    }
    for (size_t i = 0; i < count; i++) {
        chats[i].name = contacts_chat_name(contacts, arena, &chats[i]);
        print(cli_format_chat(arena, &chats[i], options->json));
    }
    return 0;
}

static int print_history(ChatDb *db, Arena *arena, const Contacts *contacts, const Options *options)
{
    Message *messages;
    size_t count;
    Err err;
    if (chatdb_history(db, arena, options->chat_id, options->limit, &messages, &count, &err) != ERR_OK) {
        return fail(&err);
    }
    for (size_t i = 0; i < count; i++) {
        name_people(contacts, arena, &messages[i]);
        print(cli_format_message(arena, &messages[i], options->json, false));
    }
    return 0;
}

// print_new_messages runs until interrupted.
static int print_new_messages(ChatDb *db, Arena *arena, const Contacts *contacts, const Options *options)
{
    MessageWatch watch;
    Err err;
    if (message_watch_open(db, options->chat_id, &watch, &err) != ERR_OK) {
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
            name_people(contacts, arena, &messages[i]);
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
    return message_send_to_chat(arena, guid, options->text, err);
}

// Sending to a handle needs no chat.db, so it works without Full Disk Access.
// A name is a named chat, and Messages would take it for a new handle.
static int send_message(const Options *options)
{
    Arena *arena = arena_create(0);
    Err err;
    Error error = recipient_is_handle(options->to) ? message_send(arena, options->to, options->text, &err)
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
    int status = options.command == COMMAND_CHATS     ? print_chats(db, arena, contacts, &options)
                 : options.command == COMMAND_HISTORY ? print_history(db, arena, contacts, &options)
                                                      : print_new_messages(db, arena, contacts, &options);
    chatdb_close(db);
    arena_destroy(arena);
    return status;
}
