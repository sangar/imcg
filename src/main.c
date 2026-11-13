#include <stdio.h>

#include "mc/core/base.h"
#include "mc/platform/platform.h"

#include "chatdb/chatdb.c"
#include "cli.c"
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

static int print_chats(ChatDb *db, Arena *arena, const Options *options)
{
    Chat *chats;
    size_t count;
    Err err;
    if (chatdb_chats(db, arena, options->limit, &chats, &count, &err) != ERR_OK) {
        return fail(&err);
    }
    for (size_t i = 0; i < count; i++) {
        print(cli_format_chat(arena, &chats[i], options->json));
    }
    return 0;
}

static int print_history(ChatDb *db, Arena *arena, const Options *options)
{
    Message *messages;
    size_t count;
    Err err;
    if (chatdb_history(db, arena, options->chat_id, options->limit, &messages, &count, &err) != ERR_OK) {
        return fail(&err);
    }
    for (size_t i = 0; i < count; i++) {
        print(cli_format_message(arena, &messages[i], options->json, false));
    }
    return 0;
}

// print_new_messages runs until interrupted.
static int print_new_messages(ChatDb *db, Arena *arena, const Options *options)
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
            print(cli_format_message(arena, &messages[i], options->json, options->chat_id == 0));
        }
        fflush(stdout);
        arena_release(mark);
    }
}

// send_message needs no chat.db, so it works without Full Disk Access.
static int send_message(const Options *options)
{
    Arena *arena = arena_create(0);
    Err err;
    Error error = message_send(arena, options->to, options->text, &err);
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
        arena_destroy(arena);
        return fail(&err);
    }
    int status = options.command == COMMAND_CHATS     ? print_chats(db, arena, &options)
                 : options.command == COMMAND_HISTORY ? print_history(db, arena, &options)
                                                      : print_new_messages(db, arena, &options);
    chatdb_close(db);
    arena_destroy(arena);
    return status;
}
