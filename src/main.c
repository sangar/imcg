#include <stdio.h>

#include "mc/core/base.h"
#include "mc/platform/platform.h"
#include "mc/platform/terminal.h"

#include "chatdb/chatdb.h"
#include "chatdb/contacts.h"
#include "cli.h"
#include "send.h"
#include "tui.h"
#include "watch_cmd.h"

#include "chatdb/chatdb.c"
#include "cli.c"
#include "chatdb/contacts.c"
#include "send.c"
#include "typedstream.c"
#include "watch_cmd.c"
#include "loader.c"
#include "pictures.c"
#include "playing.c"
#include "tui.c"

enum { EXIT_USAGE = 2, EXIT_INTERRUPTED = 130, STANDARD_INPUT = 0, STANDARD_OUTPUT = 1 };

static int fail(const Err *err)
{
    fprintf(stderr, "imcg: %s\n", err->msg);
    return 1;
}

static String db_path(Arena *arena, const Options *options)
{
    return options->db.len > 0 ? options->db : chatdb_default_path(arena);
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
    if (contacts_chats(db, contacts, arena, CHATDB_ALL, &chats, &count, &err) != ERR_OK) {
        return fail(&err);
    }
    size_t printed = 0;
    for (size_t i = 0; i < count && printed < options->limit; i++) {
        if (!options->unread_only || chats[i].unread_count > 0) {
            print(cli_format_chat(arena, &chats[i], options->json));
            printed++;
        }
    }
    return 0;
}

// message_filter is the filter --participants, --start and --end ask for.
static MessageFilter message_filter(Arena *arena, const Options *options)
{
    MessageFilter filter = { .start_ms = options->start_ms, .end_ms = options->end_ms };
    for (size_t i = 0; i < options->participant_count; i++) {
        StringList handles = str_split(arena, S(options->participants[i]), ',');
        for (size_t j = 0; j < handles.count; j++) {
            String handle = str_trim(handles.items[j]);
            if (handle.len > 0) {
                strlist_push(arena, &filter.senders, handle);
            }
        }
    }
    return filter;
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
    MessageFilter filter = message_filter(arena, options);
    if (find_chat(db, arena, contacts, options->chat_id, &chat, &err) != ERR_OK ||
        chatdb_history(db, arena, chat.ids, chat.id_count, options->limit, &filter, &messages, &count, &err) != ERR_OK) {
        return fail(&err);
    }
    for (size_t i = count; i-- > 0;) {
        contacts_name_people(contacts, arena, &messages[i]);
        print(cli_format_message(arena, &messages[i], &chat, options->json, options->attachments));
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
        message_watch_open(db, chat.ids, chat.id_count, message_filter(arena, options), options->since_rowid, &watch,
                           &err) != ERR_OK) {
        return fail(&err);
    }
    for (;;) {
        if (!watch.behind) {
            clock_sleep_ms(options->poll_ms > WATCH_MIN_POLL_MS ? options->poll_ms : WATCH_MIN_POLL_MS);
        }
        ArenaMark mark = arena_mark(arena);
        Message *messages;
        size_t count;
        if (message_watch_next(&watch, arena, &messages, &count, &err) != ERR_OK) {
            return fail(&err);
        }
        for (size_t i = 0; i < count; i++) {
            if (messages[i].reaction.len > 0 && !options->reactions) {
                continue;
            }
            const Chat *merged = contacts_chat_with_id(chats, chat_count, messages[i].chat_id);
            Chat alone = { .id = messages[i].chat_id };
            contacts_name_people(contacts, arena, &messages[i]);
            print(cli_format_message(arena, &messages[i], merged != nullptr ? merged : &alone, options->json,
                                     options->attachments));
        }
        fflush(stdout);
        arena_release(mark);
    }
}

static const Chat *chat_with_identifier(const Chat *chats, size_t count, String identifier)
{
    for (size_t i = 0; i < count; i++) {
        if (str_equal(chats[i].identifier, identifier)) {
            return &chats[i];
        }
    }
    return nullptr;
}

// find_chat_guid finds the guid of the chat send goes to: by --chat-id or
// --chat-identifier, or by the name `chats` shows, so a person's chat is found
// by their contact name. A chat id of merged chats is the newest of them.
[[nodiscard]] static Error find_chat_guid(Arena *arena, const Options *options, String *guid, Err *err)
{
    ChatDb *db;
    Error error = chatdb_open(arena, db_path(arena, options), &db, err);
    if (error != ERR_OK) {
        return error;
    }
    Chat *chats;
    size_t count;
    error = options->chat_identifier.len > 0
                ? chatdb_chats(db, arena, CHATDB_ALL, &chats, &count, err)
                : contacts_chats(db, contacts_load(arena, contacts_default_dir(arena)), arena, CHATDB_ALL, &chats, &count,
                                 err);
    chatdb_close(db);
    if (error != ERR_OK) {
        return error;
    }
    const Chat *chat = options->chat_id != 0                ? contacts_chat_with_id(chats, count, options->chat_id)
                       : options->chat_identifier.len > 0 ? chat_with_identifier(chats, count, options->chat_identifier)
                                                          : contacts_chat_named(chats, count, options->to);
    if (chat == nullptr && options->chat_id != 0) {
        return err_set(err, ERR_NOT_FOUND, "no chat with id %lld in Messages", (long long)options->chat_id);
    }
    if (chat == nullptr) {
        String name = options->chat_identifier.len > 0 ? options->chat_identifier : options->to;
        return err_set(err, ERR_NOT_FOUND, "no chat named '%.*s' in Messages", (int)name.len, name.data);
    }
    *guid = chat->guid;
    return ERR_OK;
}

// send_to sends to a handle when guid is empty, else to that chat.
[[nodiscard]] static Error send_to(Arena *arena, const Options *options, String guid, Content kind, String content,
                                   Err *err)
{
    return guid.len == 0 ? message_send(arena, options->to, options->service, kind, content, err)
                         : message_send_to_chat(arena, guid, kind, content, err);
}

// Sending to a handle or a chat guid needs no chat.db, so it works without
// Full Disk Access. A name is a chat, and Messages would take it for a new
// handle. The file goes first, as Messages shows a photo above its caption,
// and a missing one stops the text from going alone.
static int send_message(const Options *options)
{
    Arena *arena = arena_create(0);
    Err err;
    String guid = options->chat_guid;
    bool to_handle = options->to.len > 0 && recipient_is_handle(options->to);
    Error error = to_handle || guid.len > 0 ? ERR_OK : find_chat_guid(arena, options, &guid, &err);
    if (error == ERR_OK && options->file.len > 0) {
        error = send_to(arena, options, guid, CONTENT_FILE, options->file, &err);
    }
    if (error == ERR_OK && options->text.len > 0) {
        error = send_to(arena, options, guid, CONTENT_TEXT, options->text, &err);
    }
    if (error == ERR_OK) {
        print(options->json ? S("{\"status\":\"sent\"}\n") : S("sent\n"));
    }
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
        return EXIT_USAGE;
    }
    if (options.command == COMMAND_TUI &&
        !(terminal_is_terminal(STANDARD_INPUT) && terminal_is_terminal(STANDARD_OUTPUT))) {
        fprintf(stderr, "imcg: the full-screen view needs a terminal; run imcg chats, history, watch or send instead\n");
        return EXIT_USAGE;
    }
    if (options.command == COMMAND_SEND) {
        return send_message(&options);
    }
    Arena *arena = arena_create(0);
    ChatDb *db;
    if (chatdb_open(arena, db_path(arena, &options), &db, &err) != ERR_OK) {
        open_settings(arena, FULL_DISK_ACCESS_PANE);
        arena_destroy(arena);
        return fail(&err);
    }
    Contacts *contacts = contacts_load(arena, options.no_contacts ? S("") : contacts_default_dir(arena));
    if (options.command == COMMAND_TUI) {
        bool interrupted;
        Error error = run_tui(db, contacts, &interrupted, &err);
        chatdb_close(db);
        arena_destroy(arena);
        return error != ERR_OK ? fail(&err) : interrupted ? EXIT_INTERRUPTED : 0;
    }
    int status = options.command == COMMAND_CHATS     ? print_chats(db, arena, contacts, &options)
                 : options.command == COMMAND_HISTORY ? print_history(db, arena, contacts, &options)
                                                      : print_new_messages(db, arena, contacts, &options);
    chatdb_close(db);
    arena_destroy(arena);
    return status;
}
