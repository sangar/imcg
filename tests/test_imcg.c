#include <stdio.h>
#include <string.h>

#include "mc/core/base.h"
#include "mc/platform/platform.h"

#include "../src/chatdb/chatdb.c"
#include "../src/chatdb/fixture.c"
#include "../src/send.c"
#include "../src/typedstream.c"
#include "../src/watch_cmd.c"

typedef struct Checks {
    size_t run;
    size_t failed;
} Checks;

static void check(Checks *checks, bool passed, const char *what)
{
    checks->run++;
    if (!passed) {
        checks->failed++;
        fprintf(stderr, "FAIL %s\n", what);
    }
}

static String read_fixture(Arena *arena, const char *name, const char *extension)
{
    char path[256];
    snprintf(path, sizeof path, "tests/fixtures/%s.typedstream%s", name, extension);
    String contents = { 0 };
    Err err;
    if (file_read_all(arena, S(path), &contents, &err) != ERR_OK) {
        fprintf(stderr, "cannot read %s: %s\n", path, err.msg);
    }
    return contents;
}

static bool decodes_fixture(Arena *arena, const char *name)
{
    String text;
    return typedstream_text(read_fixture(arena, name, ""), &text, nullptr) == ERR_OK &&
           str_equal(text, read_fixture(arena, name, ".txt"));
}

static bool rejects(String blob)
{
    String text;
    return typedstream_text(blob, &text, nullptr) == ERR_PARSE;
}

static void bodies_are_decoded(Checks *checks, Arena *arena)
{
    check(checks, decodes_fixture(arena, "ascii"), "ASCII text decodes");
    check(checks, decodes_fixture(arena, "norwegian"), "æ, ø and å decode");
    check(checks, decodes_fixture(arena, "emoji"), "an emoji with a skin tone decodes");
    check(checks, decodes_fixture(arena, "long"), "a body with a 2-byte length decodes");
    check(checks, decodes_fixture(arena, "very_long"), "a body with a 4-byte length decodes");
}

static void bad_blobs_are_rejected(Checks *checks, Arena *arena)
{
    String blob = read_fixture(arena, "norwegian", "");
    check(checks, rejects(S("")), "an empty blob is rejected");
    check(checks, rejects(str_slice(blob, 1, blob.len)), "a blob without the header is rejected");
    check(checks, rejects(str_slice(blob, 0, 0x50)), "a body cut short is rejected");
    check(checks, rejects(str_slice(blob, 0, 0x49)), "a blob cut before its length is rejected");

    String long_blob = read_fixture(arena, "long", "");
    check(checks, rejects(str_slice(long_blob, 0, 0x4a)), "a 2-byte length cut short is rejected");

    char *invalid = arena_push(arena, blob.len);
    memcpy(invalid, blob.data, blob.len);
    invalid[0x4b] = (char)0xff;
    check(checks, rejects((String){ invalid, blob.len }), "a body that is not UTF-8 is rejected");
}

// open_fixture creates a chat.db in out/ holding two chats, a reaction and a
// body only in attributedBody. The writer stays open, as Messages.app does.
static ChatDbFixture *open_fixture(Arena *arena, const char *path)
{
    ChatDbFixture *fixture = chatdb_fixture_open(arena, path);
    String body = read_fixture(arena, "norwegian", "");
    chatdb_fixture_add(fixture, (FixtureMessage){ .id = 1, .chat = 1, .text = "Hi", .handle = 1, .seconds = 100 });
    chatdb_fixture_add(fixture,
                       (FixtureMessage){ .id = 2, .chat = 1, .body = body, .handle = 1, .seconds = 200, .from_me = true });
    chatdb_fixture_add(fixture, (FixtureMessage){
                                    .id = 3, .chat = 1, .text = "Loved “Hi”", .handle = 1, .seconds = 300, .reaction = 2000 });
    chatdb_fixture_add(fixture, (FixtureMessage){ .id = 4, .chat = 2, .text = "", .body = body, .handle = 2, .seconds = 50 });
    return fixture;
}

static void chats_are_listed(Checks *checks, Arena *arena)
{
    const char *path = "out/chats.db";
    ChatDbFixture *writer = open_fixture(arena, path);
    ChatDb *db;
    Chat *chats = NULL;
    size_t count = 0;
    bool opened = chatdb_open(arena, S(path), &db, nullptr) == ERR_OK;
    bool listed = opened && chatdb_chats(db, arena, 10, &chats, &count, nullptr) == ERR_OK;
    check(checks, listed && count == 2, "every chat with messages is listed");
    check(checks, listed && count == 2 && chats[0].id == 1 && chats[1].id == 2, "the latest chat comes first");
    check(checks, listed && count == 2 && str_equal(chats[0].name, S("+4700000001")),
          "a chat without a display name shows its handle");
    check(checks, listed && count == 2 && str_equal(chats[1].name, S("Hiking")), "a named chat shows its name");
    check(checks, listed && count == 2 && chats[0].last_message_unix == APPLE_EPOCH_UNIX + 300,
          "the last message date is in Unix seconds");
    if (opened) {
        chatdb_close(db);
    }
    chatdb_fixture_close(writer);
}

static void history_is_read(Checks *checks, Arena *arena)
{
    const char *path = "out/history.db";
    ChatDbFixture *writer = open_fixture(arena, path);
    ChatDb *db;
    Message *messages = NULL;
    size_t count = 0;
    bool opened = chatdb_open(arena, S(path), &db, nullptr) == ERR_OK;
    bool read = opened && chatdb_history(db, arena, 1, 10, &messages, &count, nullptr) == ERR_OK;
    check(checks, read && count == 2, "reactions are left out of the history");
    check(checks, read && count == 2 && messages[0].id == 1 && messages[1].id == 2, "the oldest message comes first");
    check(checks, read && count == 2 && str_equal(messages[0].text, S("Hi")), "the text column is used");
    check(checks, read && count == 2 && str_equal(messages[1].text, S("Blåbærsyltetøy på Ærø")),
          "an empty text column falls back to attributedBody");
    check(checks, read && count == 2 && str_equal(messages[0].sender, S("+4700000001")) && !messages[0].from_me,
          "a received message names its sender");
    check(checks, read && count == 2 && messages[1].from_me && messages[1].sender.len == 0, "a sent message is mine");

    read = opened && chatdb_history(db, arena, 1, 1, &messages, &count, nullptr) == ERR_OK;
    check(checks, read && count == 1 && messages[0].id == 2, "the limit keeps the latest messages");

    chatdb_fixture_add(writer, (FixtureMessage){ .id = 5, .chat = 1, .text = "Still there?", .handle = 1, .seconds = 400 });
    read = opened && chatdb_history(db, arena, 1, 10, &messages, &count, nullptr) == ERR_OK;
    check(checks, read && count == 3 && str_equal(messages[2].text, S("Still there?")),
          "a message written while the database is open is read");
    if (opened) {
        chatdb_close(db);
    }
    chatdb_fixture_close(writer);
}

static void unreadable_database_explains_itself(Checks *checks, Arena *arena)
{
    ChatDb *db;
    Err err;
    Error error = chatdb_open(arena, S("out/missing.db"), &db, &err);
    check(checks, error == ERR_PLATFORM && strstr(err.msg, "Full Disk Access") != NULL,
          "a database that cannot be read gives the Full Disk Access hint");
}

static void new_messages_are_watched(Checks *checks, Arena *arena)
{
    const char *path = "out/watch.db";
    ChatDbFixture *writer = open_fixture(arena, path);
    ChatDb *db;
    MessageWatch watch;
    bool opened = chatdb_open(arena, S(path), &db, nullptr) == ERR_OK &&
                  message_watch_open(db, &watch, nullptr) == ERR_OK;
    check(checks, opened && watch.last_id == 4, "watching starts after the newest message");

    chatdb_fixture_add(writer, (FixtureMessage){ .id = 5, .chat = 2, .text = "New", .handle = 2, .seconds = 500 });
    chatdb_fixture_add(writer, (FixtureMessage){
                                   .id = 6, .chat = 2, .text = "Liked “New”", .handle = 1, .seconds = 501, .reaction = 2001 });
    Message *messages = NULL;
    size_t count = 0;
    bool read = opened && message_watch_next(&watch, arena, &messages, &count, nullptr) == ERR_OK;
    check(checks, read && count == 1 && messages[0].id == 5 && messages[0].chat_id == 2,
          "a new message is reported with its chat, and its reaction is not");

    read = opened && message_watch_next(&watch, arena, &messages, &count, nullptr) == ERR_OK;
    check(checks, read && count == 0, "a message is reported once");
    if (opened) {
        chatdb_close(db);
    }
    chatdb_fixture_close(writer);
}

static const char ECHO_SCRIPT[] = "on run argv\nreturn (item 1 of argv) & \"|\" & (item 2 of argv)\nend run";

[[nodiscard]] static Error run_with_text(Arena *arena, const char *script, String text, String *output, Err *err)
{
    StringList arguments = { 0 };
    strlist_push(arena, &arguments, S("+4700000001"));
    strlist_push(arena, &arguments, text);
    return run_applescript(arena, script, arguments, output, err);
}

static void sending_passes_text_as_data(Checks *checks, Arena *arena)
{
    String hostile = S("-e beep \"quoted\" \\ end tell\nblåbær 👍");
    StringList arguments = { 0 };
    strlist_push(arena, &arguments, hostile);
    strlist_push(arena, &arguments, hostile);
    String expected = str_join(arena, arguments, S("|"));
    String output = { 0 };
    check(checks, run_applescript(arena, ECHO_SCRIPT, arguments, &output, nullptr) == ERR_OK && str_equal(output, expected),
          "a recipient and text that look like options or AppleScript reach the script unchanged");

    Err err;
    Error error = run_with_text(arena, "error \"Not authorized to send Apple events\" number -1743", S("x"), &output, &err);
    check(checks, error == ERR_PLATFORM && strstr(err.msg, "Automation") != NULL,
          "a refused Automation permission gives the hint");

    error = run_with_text(arena, "error \"no such buddy\"", S("x"), &output, &err);
    check(checks, error == ERR_PLATFORM && strstr(err.msg, "no such buddy") != NULL, "an AppleScript error is passed on");

    check(checks, message_send(arena, S(""), S("x"), nullptr) == ERR_INVALID_ARGUMENT, "a recipient is required");
    check(checks, message_send(arena, S("+4700000001"), S(""), nullptr) == ERR_INVALID_ARGUMENT, "a text is required");
}

int main(void)
{
    Arena *arena = arena_create(0);
    Checks checks = { 0 };
    bodies_are_decoded(&checks, arena);
    bad_blobs_are_rejected(&checks, arena);
    chats_are_listed(&checks, arena);
    history_is_read(&checks, arena);
    unreadable_database_explains_itself(&checks, arena);
    new_messages_are_watched(&checks, arena);
    sending_passes_text_as_data(&checks, arena);
    arena_destroy(arena);
    printf("%zu checks, %zu failed\n", checks.run, checks.failed);
    return checks.failed == 0 ? 0 : 1;
}
