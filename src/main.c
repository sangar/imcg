#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "mc/core/base.h"
#include "mc/platform/platform.h"

#include "chatdb/chatdb.c"
#include "send.c"
#include "typedstream.c"
#include "watch_cmd.c"

enum { CHATS_SHOWN = 20, MESSAGES_SHOWN = 50, DATE_LEN = 32 };

static const char USAGE[] = "usage: imcg chats\n"
                            "       imcg history <chat-id>\n"
                            "       imcg watch\n"
                            "       imcg send <to> <text>\n";

static void format_date(int64_t unix_seconds, char out[DATE_LEN])
{
    time_t seconds = (time_t)unix_seconds;
    struct tm local;
    localtime_r(&seconds, &local);
    strftime(out, DATE_LEN, "%Y-%m-%d %H:%M", &local);
}

static int fail(const Err *err)
{
    fprintf(stderr, "imcg: %s\n", err->msg);
    return 1;
}

static void print_message(const Message *message)
{
    char date[DATE_LEN];
    format_date(message->sent_unix, date);
    String sender = message->from_me ? S("me") : message->sender;
    String text = message->text.len > 0 ? message->text : S("(no text)");
    printf("%s\t%.*s\t%.*s\n", date, (int)sender.len, sender.data, (int)text.len, text.data);
}

static int print_chats(ChatDb *db, Arena *arena)
{
    Chat *chats;
    size_t count;
    Err err;
    if (chatdb_chats(db, arena, CHATS_SHOWN, &chats, &count, &err) != ERR_OK) {
        return fail(&err);
    }
    for (size_t i = 0; i < count; i++) {
        char date[DATE_LEN];
        format_date(chats[i].last_message_unix, date);
        printf("%lld\t%s\t%.*s\n", (long long)chats[i].id, date, (int)chats[i].name.len, chats[i].name.data);
    }
    return 0;
}

static bool parse_chat_id(const char *arg, int64_t *chat_id)
{
    char *end;
    long long parsed = strtoll(arg, &end, 10);
    *chat_id = parsed;
    return end != arg && *end == '\0' && parsed > 0;
}

static int print_history(ChatDb *db, Arena *arena, int64_t chat_id)
{
    Message *messages;
    size_t count;
    Err err;
    if (chatdb_history(db, arena, chat_id, MESSAGES_SHOWN, &messages, &count, &err) != ERR_OK) {
        return fail(&err);
    }
    for (size_t i = 0; i < count; i++) {
        print_message(&messages[i]);
    }
    return 0;
}

// print_new_messages runs until interrupted, printing each new message with its chat id.
static int print_new_messages(ChatDb *db, Arena *arena)
{
    MessageWatch watch;
    Err err;
    if (message_watch_open(db, &watch, &err) != ERR_OK) {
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
            printf("%lld\t", (long long)messages[i].chat_id);
            print_message(&messages[i]);
        }
        fflush(stdout);
        arena_release(mark);
    }
}

// send_message needs no chat.db, so it works without Full Disk Access.
static int send_message(const char *to, const char *text)
{
    Arena *arena = arena_create(0);
    Err err;
    Error error = message_send(arena, S(to), S(text), &err);
    arena_destroy(arena);
    return error == ERR_OK ? 0 : fail(&err);
}

int main(int argc, char **argv)
{
    bool chats = argc == 2 && strcmp(argv[1], "chats") == 0;
    bool history = argc == 3 && strcmp(argv[1], "history") == 0;
    bool watch = argc == 2 && strcmp(argv[1], "watch") == 0;
    bool send = argc == 4 && strcmp(argv[1], "send") == 0;
    if (!chats && !history && !watch && !send) {
        fputs(USAGE, stderr);
        return 2;
    }
    if (send) {
        return send_message(argv[2], argv[3]);
    }
    int64_t chat_id = 0;
    if (history && !parse_chat_id(argv[2], &chat_id)) {
        fprintf(stderr, "imcg: chat id must be a number from `imcg chats`, not '%s'\n", argv[2]);
        return 2;
    }
    Arena *arena = arena_create(0);
    ChatDb *db;
    Err err;
    if (chatdb_open(arena, chatdb_default_path(arena), &db, &err) != ERR_OK) {
        arena_destroy(arena);
        return fail(&err);
    }
    int status = chats     ? print_chats(db, arena)
                 : history ? print_history(db, arena, chat_id)
                           : print_new_messages(db, arena);
    chatdb_close(db);
    arena_destroy(arena);
    return status;
}
