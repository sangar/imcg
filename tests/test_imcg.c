#include <stdio.h>
#include <string.h>

#include "mc/core/base.h"
#include "mc/platform/platform.h"
#include "mc/text/path.h"

#include "../src/chatdb/chatdb.c"
#include "../src/chatdb/fixture.c"
#include "../src/chatdb/contacts.c"
#include "../src/cli.c"
#include "../src/send.c"
#include "../src/typedstream.c"
#include "../src/watch_cmd.c"
#include "../src/loader.c"
#include "../src/pictures.c"
#include "../src/playing.c"
#include "../src/tui.c"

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
                       (FixtureMessage){ .id = 2, .chat = 1, .body = body, .handle = 1, .seconds = 200, .from_me = true, .read = true });
    chatdb_fixture_add(fixture, (FixtureMessage){
                                    .id = 3, .chat = 1, .text = "Loved “Hi”", .handle = 1, .seconds = 300, .reaction = 2000, .reacts_to = 1 });
    chatdb_fixture_add(fixture, (FixtureMessage){ .id = 4, .chat = 2, .text = "", .body = body, .handle = 2, .seconds = 50, .read = true });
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
    check(checks, listed && count == 2 && chats[1].named && !chats[0].named && chats[1].participants.count == 2,
          "a chat knows whether it is named, and its participants");
    check(checks, listed && count == 2 && chats[0].unread_count == 1 && chats[1].unread_count == 0,
          "a chat counts the received messages not read, leaving out tapbacks");
    check(checks, listed && count == 2 && chats[0].last_message_ms == (APPLE_EPOCH_UNIX + 300) * 1000,
          "the last message date is in Unix milliseconds");
    check(checks, listed && count == 2 && str_equal(chats[0].identifier, S("+4700000001")) &&
                      str_equal(chats[0].service, S("iMessage")) && str_equal(chats[0].account_id, S("acct-1")) &&
                      str_equal(chats[0].account_login, S("E:me@example.com")) &&
                      str_equal(chats[0].last_addressed_handle, S("me@example.com")) && chats[1].account_id.len == 0,
          "a chat has its identifier, service and account fields");
    check(checks, listed && count == 2 && !chat_is_group(&chats[0]) && chat_is_group(&chats[1]),
          "a chat whose guid has ;+; is a group");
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
    bool read = opened && chatdb_history(db, arena, (int64_t[]){ 1 }, 1, 10, &(MessageFilter){ 0 }, &messages, &count, nullptr) == ERR_OK;
    check(checks, read && count == 2, "reactions are left out of the history");
    check(checks, read && count == 2 && messages[0].id == 1 && messages[1].id == 2, "the oldest message comes first");
    check(checks, read && count == 2 && str_equal(messages[0].text, S("Hi")), "the text column is used");
    check(checks, read && count == 2 && str_equal(messages[1].text, S("Blåbærsyltetøy på Ærø")),
          "an empty text column falls back to attributedBody");
    check(checks, read && count == 2 && str_equal(messages[0].sender, S("+4700000001")) && !messages[0].from_me,
          "a received message names its sender");
    check(checks, read && count == 2 && messages[1].from_me && messages[1].sender.len == 0, "a sent message is mine");
    check(checks, read && count == 2 && !messages[0].read && messages[1].read,
          "a received message not yet read is unread, and a sent one the recipient read is read");
    check(checks, read && count == 2 && messages[1].read_ms == (APPLE_EPOCH_UNIX + 200) * 1000 && messages[0].read_ms == 0,
          "a read message has the time it was read");
    check(checks, read && count == 2 && str_equal(messages[0].guid, S("msg-1")) &&
                      str_equal(messages[1].destination_caller_id, S("me@example.com")) &&
                      messages[0].destination_caller_id.len == 0,
          "a message has its guid, and one of yours the handle it went from");

    read = opened && chatdb_history(db, arena, (int64_t[]){ 1 }, 1, 1, &(MessageFilter){ 0 }, &messages, &count, nullptr) == ERR_OK;
    check(checks, read && count == 1 && messages[0].id == 2, "the limit keeps the latest messages");

    chatdb_fixture_add(writer, (FixtureMessage){ .id = 5, .chat = 1, .text = "Still there?", .handle = 1, .seconds = 400 });
    read = opened && chatdb_history(db, arena, (int64_t[]){ 1 }, 1, 10, &(MessageFilter){ 0 }, &messages, &count, nullptr) == ERR_OK;
    check(checks, read && count == 3 && str_equal(messages[2].text, S("Still there?")),
          "a message written while the database is open is read");

    chatdb_fixture_add(writer, (FixtureMessage){ .id = 6, .chat = 1, .text = "\xEF\xBF\xBC", .handle = 1, .seconds = 500,
                                                 .attachment = "~/Library/Messages/Attachments/ab/photo.heic" });
    read = opened && chatdb_history(db, arena, (int64_t[]){ 1 }, 1, 10, &(MessageFilter){ 0 }, &messages, &count, nullptr) == ERR_OK;
    String expected = str_concat(arena, env_home(arena), S("/Library/Messages/Attachments/ab/photo.heic"));
    check(checks, read && count == 4 && messages[0].reaction_count == 1 && str_equal(messages[0].reactions[0].emoji, S("❤️")) &&
                      str_equal(messages[0].reactions[0].sender, S("+4700000001")),
          "a message carries its tapbacks");
    check(checks, read && count == 4 && messages[3].attachment_count == 1 &&
                      str_equal(messages[3].attachments[0].path, expected) && messages[3].text.len == 0,
          "an attachment has its full path, and its placeholder is left out of the text");
    check(checks, read && count == 4 && messages[3].attachment_count == 1 &&
                      str_equal(messages[3].attachments[0].filename, S("~/Library/Messages/Attachments/ab/photo.heic")) &&
                      str_equal(messages[3].attachments[0].transfer_name, S("photo.heic")) &&
                      str_equal(messages[3].attachments[0].uti, S("public.heic")) &&
                      str_equal(messages[3].attachments[0].mime_type, S("image/heic")) &&
                      messages[3].attachments[0].total_bytes == 2048 && !messages[3].attachments[0].is_sticker &&
                      messages[3].attachments[0].missing,
          "an attachment has its metadata, and one not on disk is missing");
    check(checks, read && count == 4 && messages[0].reactions[0].id == 3 &&
                      str_equal(messages[0].reactions[0].type, S("love")) &&
                      messages[0].reactions[0].sent_ms == (APPLE_EPOCH_UNIX + 300) * 1000,
          "a tapback has its id, type and time");

    chatdb_fixture_add(writer, (FixtureMessage){ .id = 7, .chat = 1, .text = "Fixed", .handle = 1, .seconds = 600, .edited = true,
                                                 .replies_to = 1 });
    chatdb_fixture_add(writer, (FixtureMessage){ .id = 8, .chat = 1, .handle = 1, .seconds = 700, .unsent = true });
    chatdb_fixture_add(writer, (FixtureMessage){ .id = 9, .chat = 1, .handle = 2, .seconds = 800, .reaction = 2006,
                                                 .reacts_to = 1, .emoji = "🎉" });
    chatdb_fixture_add(writer, (FixtureMessage){ .id = 10, .chat = 1, .handle = 1, .seconds = 900, .reaction = 3000, .reacts_to = 1 });
    read = opened && chatdb_history(db, arena, (int64_t[]){ 1 }, 1, 10, &(MessageFilter){ 0 }, &messages, &count, nullptr) == ERR_OK;
    check(checks, read && count == 6 && messages[4].edited_ms == (APPLE_EPOCH_UNIX + 600) * 1000 && messages[4].unsent_ms == 0,
          "an edited message has its edit time");
    check(checks, read && count == 6 && messages[5].unsent_ms == (APPLE_EPOCH_UNIX + 700) * 1000,
          "an unsent message has its unsend time");
    check(checks, read && count == 6 && str_equal(messages[4].thread_originator_guid, S("msg-1")) &&
                      messages[5].thread_originator_guid.len == 0,
          "a reply names the thread's first message");
    check(checks, read && count == 6 && messages[0].reaction_count == 1 && str_equal(messages[0].reactions[0].emoji, S("🎉")) &&
                      str_equal(messages[0].reactions[0].sender, S("friend@example.com")),
          "a tapback taken back is gone, and a custom one shows its emoji");

    chatdb_fixture_add(writer, (FixtureMessage){ .id = 11, .chat = 1, .seconds = 1000, .from_me = true, .item_type = 4 });
    chatdb_fixture_add(writer, (FixtureMessage){ .id = 12, .chat = 1, .handle = 1, .seconds = 1100, .item_type = 4,
                                                 .share_status = 1 });
    read = opened && chatdb_history(db, arena, (int64_t[]){ 1 }, 1, 10, &(MessageFilter){ 0 }, &messages, &count, nullptr) == ERR_OK;
    check(checks, read && count == 8 && messages[6].event == EVENT_LOCATION_STARTED &&
                      messages[7].event == EVENT_LOCATION_STOPPED,
          "starting and stopping sharing location are marked");

    chatdb_fixture_add(writer, (FixtureMessage){ .id = 13, .chat = 1, .seconds = 1200, .from_me = true, .item_type = 1,
                                                 .other_handle = 2 });
    chatdb_fixture_add(writer, (FixtureMessage){ .id = 14, .chat = 1, .handle = 1, .seconds = 1300, .item_type = 2,
                                                 .group_title = "Trip" });
    chatdb_fixture_add(writer, (FixtureMessage){ .id = 15, .chat = 1, .handle = 1, .seconds = 1400, .item_type = 3,
                                                 .group_action = 2 });
    read = opened && chatdb_history(db, arena, (int64_t[]){ 1 }, 1, 3, &(MessageFilter){ 0 }, &messages, &count, nullptr) == ERR_OK;
    check(checks, read && count == 3 && messages[0].event == EVENT_MEMBER_ADDED &&
                      str_equal(messages[0].member, S("friend@example.com")),
          "adding someone to a group names who");
    check(checks, read && count == 3 && messages[1].event == EVENT_GROUP_RENAMED && str_equal(messages[1].group_title, S("Trip")),
          "renaming a group gives the new name");
    check(checks, read && count == 3 && messages[2].event == EVENT_GROUP_PHOTO_REMOVED, "removing the group photo is marked");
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
                  message_watch_open(db, nullptr, 0, (MessageFilter){ 0 }, 0, &watch, nullptr) == ERR_OK;
    check(checks, opened && watch.last_id == 4, "watching starts after the newest message");

    chatdb_fixture_add(writer, (FixtureMessage){ .id = 5, .chat = 2, .text = "New", .handle = 2, .seconds = 500 });
    chatdb_fixture_add(writer, (FixtureMessage){
                                   .id = 6, .chat = 2, .text = "Liked “New”", .handle = 1, .seconds = 501, .reaction = 2001, .reacts_to = 5 });
    Message *messages = NULL;
    size_t count = 0;
    bool read = opened && message_watch_next(&watch, arena, &messages, &count, nullptr) == ERR_OK;
    check(checks, read && count == 2 && messages[0].id == 5 && messages[0].chat_id == 2,
          "a new message is reported with its chat");
    check(checks, read && count == 2 && str_equal(messages[1].reaction, S("👍")) && !messages[1].removed &&
                      str_equal(messages[1].reacted_to_text, S("New")) && str_equal(messages[1].text, S("Liked “New”")),
          "a new tapback is reported with its own text and the text it reacts to");
    check(checks, read && count == 2 && str_equal(messages[1].reaction_type, S("like")) &&
                      str_equal(messages[1].reacted_to_guid, S("msg-5")),
          "a new tapback has its type and the guid it reacts to");

    read = opened && message_watch_next(&watch, arena, &messages, &count, nullptr) == ERR_OK;
    check(checks, read && count == 0, "a message is reported once");
    if (opened) {
        chatdb_close(db);
    }
    chatdb_fixture_close(writer);
}

static void messages_are_filtered(Checks *checks, Arena *arena)
{
    const char *path = "out/filter.db";
    ChatDbFixture *writer = open_fixture(arena, path);
    ChatDb *db;
    Message *messages = NULL;
    size_t count = 0;
    bool opened = chatdb_open(arena, S(path), &db, nullptr) == ERR_OK;
    MessageFilter after_first = { .start_ms = (APPLE_EPOCH_UNIX + 150) * 1000 };
    bool read = opened && chatdb_history(db, arena, (int64_t[]){ 1 }, 1, 10, &after_first, &messages, &count, nullptr) == ERR_OK;
    check(checks, read && count == 1 && messages[0].id == 2, "--start keeps messages from that time");
    MessageFilter before_second = { .end_ms = (APPLE_EPOCH_UNIX + 200) * 1000 };
    read = opened && chatdb_history(db, arena, (int64_t[]){ 1 }, 1, 10, &before_second, &messages, &count, nullptr) == ERR_OK;
    check(checks, read && count == 1 && messages[0].id == 1, "--end keeps messages before that time");

    String mine[] = { S("ME@example.com") };
    MessageFilter from_me = { .senders = { mine, 1, 1 } };
    read = opened && chatdb_history(db, arena, (int64_t[]){ 1 }, 1, 10, &from_me, &messages, &count, nullptr) == ERR_OK;
    check(checks, read && count == 1 && messages[0].id == 2,
          "--participants matches your messages by the handle you sent from, ignoring case");
    String theirs[] = { S("nobody@example.com"), S("+4700000001") };
    MessageFilter from_them = { .senders = { theirs, 2, 2 } };
    read = opened && chatdb_history(db, arena, (int64_t[]){ 1 }, 1, 1, &from_them, &messages, &count, nullptr) == ERR_OK;
    check(checks, read && count == 1 && messages[0].id == 1, "the limit applies after --participants");

    chatdb_fixture_add(writer, (FixtureMessage){ .id = 5, .chat = 1, .seconds = 400, .from_me = true, .reaction = 2001,
                                                 .reacts_to = 1 });
    read = opened && chatdb_history(db, arena, (int64_t[]){ 1 }, 1, 10, &(MessageFilter){ 0 }, &messages, &count, nullptr) == ERR_OK;
    check(checks, read && count == 2 && messages[0].reaction_count == 2 && messages[0].reactions[1].from_me &&
                      str_equal(messages[0].reactions[1].sender, S("me@example.com")),
          "your own tapback comes from the handle you sent it from");

    MessageWatch watch;
    bool watching = opened && message_watch_open(db, nullptr, 0, from_me, 1, &watch, nullptr) == ERR_OK &&
                    message_watch_next(&watch, arena, &messages, &count, nullptr) == ERR_OK;
    check(checks, watching && count == 2 && messages[0].id == 2 && messages[1].id == 5 && watch.last_id == 5 && !watch.behind,
          "watching from a rowid replays what the filter keeps, and moves past what it leaves out");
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

    check(checks, str_contains(send_script(arena, SERVICE_SMS, CONTENT_TEXT), S("service type = SMS")) &&
                      str_contains(send_script(arena, SERVICE_AUTO, CONTENT_TEXT), S("service type = iMessage")),
          "--service sms sends through the SMS account, and auto through iMessage");
    check(checks, message_send(arena, S(""), SERVICE_AUTO, CONTENT_TEXT, S("x"), nullptr) == ERR_INVALID_ARGUMENT,
          "a recipient is required");
    check(checks,
          recipient_is_handle(S("+47 000 00 001")) && recipient_is_handle(S("a@b.no")) &&
              !recipient_is_handle(S("Hiking")),
          "a chat name is not a handle");
    check(checks, message_send(arena, S("+4700000001"), SERVICE_AUTO, CONTENT_TEXT, S(""), nullptr) == ERR_INVALID_ARGUMENT,
          "a text is required");
    check(checks, message_send(arena, S("+4700000001"), SERVICE_AUTO, CONTENT_FILE, S("out/no-such-file"), nullptr) == ERR_NOT_FOUND,
          "a missing file is not sent");
    check(checks, message_send(arena, S("+4700000001"), SERVICE_AUTO, CONTENT_FILE, S("out"), nullptr) == ERR_NOT_FOUND,
          "a directory is not sent");
    String staged;
    String original;
    String copy;
    check(checks,
          stage_attachment(arena, S("README.md"), S("out/staged"), &staged, nullptr) == ERR_OK &&
              path_is_absolute(staged) && str_contains(staged, S("/out/staged/")) &&
              str_ends_with(staged, S("/README.md")) &&
              file_read_all(arena, S("README.md"), &original, nullptr) == ERR_OK &&
              file_read_all(arena, staged, &copy, nullptr) == ERR_OK && str_equal(original, copy),
          "a file is copied, with its name, to where Messages can read it");
}

static void watch_follows_one_chat(Checks *checks, Arena *arena)
{
    const char *path = "out/watch_chat.db";
    ChatDbFixture *writer = open_fixture(arena, path);
    ChatDb *db;
    MessageWatch watch;
    bool opened = chatdb_open(arena, S(path), &db, nullptr) == ERR_OK &&
                  message_watch_open(db, (int64_t[]){ 2 }, 1, (MessageFilter){ 0 }, 0, &watch, nullptr) == ERR_OK;
    chatdb_fixture_add(writer, (FixtureMessage){ .id = 5, .chat = 1, .text = "Elsewhere", .handle = 1, .seconds = 500 });
    chatdb_fixture_add(writer, (FixtureMessage){ .id = 6, .chat = 2, .text = "Here", .handle = 2, .seconds = 501 });
    Message *messages = NULL;
    size_t count = 0;
    bool read = opened && message_watch_next(&watch, arena, &messages, &count, nullptr) == ERR_OK;
    check(checks, read && count == 1 && messages[0].id == 6, "watching one chat leaves out the others");
    if (opened) {
        chatdb_close(db);
    }
    chatdb_fixture_close(writer);
}

[[nodiscard]] static Error parse(const char *line, Options *options)
{
    char buffer[256];
    snprintf(buffer, sizeof buffer, "%s", line);
    char *argv[16] = { "imcg" };
    int argc = 1;
    for (char *word = strtok(buffer, " "); word != NULL && argc < 16; word = strtok(NULL, " ")) {
        argv[argc++] = word;
    }
    return cli_parse(argc, argv, options, nullptr);
}

static bool parse_rejects(const char *line)
{
    Options options;
    return parse(line, &options) == ERR_INVALID_ARGUMENT;
}

static void command_lines_are_parsed(Checks *checks)
{
    Options o;
    check(checks, parse("chats", &o) == ERR_OK && o.command == COMMAND_CHATS && o.limit == 20 && !o.json,
          "chats shows 20 chats as text by default");
    check(checks, parse("chats --limit 5 --json", &o) == ERR_OK && o.limit == 5 && o.json, "chats takes --limit and --json");
    check(checks, parse("history 42", &o) == ERR_OK && o.chat_id == 42 && o.limit == 50, "history shows 50 by default");
    check(checks, parse("history --json 42 --limit 3", &o) == ERR_OK && o.chat_id == 42 && o.limit == 3 && o.json,
          "history takes its flags around the chat id");
    check(checks, parse("watch", &o) == ERR_OK && o.command == COMMAND_WATCH && o.chat_id == 0, "watch follows every chat");
    check(checks, parse("watch --chat-id 7 --json", &o) == ERR_OK && o.chat_id == 7 && o.json, "watch takes --chat-id");
    check(checks, parse("send +4700000001 --hello", &o) == ERR_OK && str_equal(o.text, S("--hello")) && o.file.len == 0,
          "send takes its text verbatim, even when it looks like a flag");
    check(checks,
          parse("send +4700000001 --file a.jpg", &o) == ERR_OK && o.text.len == 0 && str_equal(o.file, S("a.jpg")),
          "send --file sends a file");
    check(checks,
          parse("send Ola Hei --file a.jpg", &o) == ERR_OK && str_equal(o.text, S("Hei")) && str_equal(o.file, S("a.jpg")),
          "send takes a text and a file together");

    check(checks, parse("", &o) == ERR_OK && o.command == COMMAND_TUI, "no command opens the full-screen view");
    check(checks, parse_rejects("chat"), "an unknown command is rejected");
    check(checks, parse_rejects("history"), "history needs a chat id");
    check(checks, parse_rejects("history abc"), "a chat id must be a number");
    check(checks, parse_rejects("history 1 2"), "history takes one chat id");
    check(checks, parse_rejects("chats --limit 0"), "a limit must be positive");
    check(checks, parse_rejects("chats --limit"), "--limit needs a value");
    check(checks, parse_rejects("chats --limit 99999999999999999999"), "a limit that overflows is rejected");
    check(checks, parse_rejects("chats --chat-id 1"), "chats does not take --chat-id");
    check(checks, parse_rejects("watch --limit 3"), "watch does not take --limit");
    check(checks, parse_rejects("send +4700000001"), "send needs a text");
    check(checks, parse_rejects("send +4700000001 --file"), "--file needs a path");
    check(checks, parse_rejects("send +4700000001 Hei extra"), "send takes one text");
}

static void imsg_command_lines_are_parsed(Checks *checks)
{
    Options o;
    check(checks,
          parse("chats --unread-only --no-contacts --db out/x.db", &o) == ERR_OK && o.unread_only && o.no_contacts &&
              str_equal(o.db, S("out/x.db")),
          "chats takes --unread-only, --no-contacts and --db");
    check(checks,
          parse("history --chat-id 42 --participants +4700000001 a@b.c --attachments", &o) == ERR_OK && o.chat_id == 42 &&
              o.participant_count == 2 && strcmp(o.participants[1], "a@b.c") == 0 && o.attachments,
          "history takes --chat-id, --participants up to the next flag and --attachments");
    check(checks,
          parse("history --chat-id 1 --start 2026-11-21T10:00:00Z --end 2026-11-21T11:00:00.250+01:00", &o) == ERR_OK &&
              o.start_ms == 1795255200000 && o.end_ms == 1795255200250,
          "history takes --start and --end as ISO 8601 times with any offset");
    check(checks,
          parse("watch --since-rowid 9000 --reactions --debounce 2s500ms", &o) == ERR_OK && o.since_rowid == 9000 &&
              o.reactions && o.poll_ms == 2500,
          "watch takes --since-rowid, --reactions and --debounce");
    check(checks, parse("watch", &o) == ERR_OK && o.poll_ms == WATCH_POLL_MS, "watch polls every 250ms by default");
    check(checks, parse("watch --debounce 1.5", &o) == ERR_OK && o.poll_ms == 1500, "a bare duration is seconds");
    check(checks,
          parse("send --to +4700000001 --text Hei --service sms --json", &o) == ERR_OK &&
              str_equal(o.to, S("+4700000001")) && str_equal(o.text, S("Hei")) && o.service == SERVICE_SMS && o.json,
          "send takes --to, --text, --service and --json");
    check(checks,
          parse("send --chat-id 42 --file a.jpg", &o) == ERR_OK && o.chat_id == 42 && str_equal(o.file, S("a.jpg")),
          "send takes --chat-id");
    check(checks, parse("send --chat-guid iMessage;+;chat1 --text x", &o) == ERR_OK && str_equal(o.chat_guid, S("iMessage;+;chat1")),
          "send takes --chat-guid");
    check(checks, parse("send --chat-identifier chat1 --text x", &o) == ERR_OK && str_equal(o.chat_identifier, S("chat1")),
          "send takes --chat-identifier");

    check(checks, parse_rejects("send --to a --chat-id 1 --text x"), "send takes one target");
    check(checks, parse_rejects("send --text x"), "send needs a target");
    check(checks, parse_rejects("send --to a --text x --service fax"), "an unknown service is rejected");
    check(checks, parse_rejects("history --chat-id 1 --start yesterday"), "a time that is not ISO 8601 is rejected");
    check(checks, parse_rejects("history --chat-id 1 --start 2026-13-01T00:00:00Z"), "a month past 12 is rejected");
    check(checks, parse_rejects("watch --debounce -1s"), "a negative duration is rejected");
    check(checks, parse_rejects("watch --debounce 5x"), "an unknown unit is rejected");
    check(checks, parse_rejects("watch --participants"), "--participants needs a handle");
    check(checks, parse_rejects("chats --reactions"), "chats does not take --reactions");
    check(checks, parse_rejects("history --since-rowid 3 --chat-id 1"), "history does not take --since-rowid");
    check(checks,
          parse("history --chat-id 1 --participants a --limit 2 --participants b c", &o) == ERR_OK &&
              o.participant_count == 3 && strcmp(o.participants[0], "a") == 0 && strcmp(o.participants[2], "c") == 0,
          "a second --participants adds to the first");
    check(checks, parse_rejects("history --chat-id 1 --start 2026-02-31T00:00:00Z"), "a day the month lacks is rejected");
    check(checks, parse_rejects("history --chat-id 1 --start 2026-11-21T10:00:00+24:00"), "an offset past 23 hours is rejected");
    check(checks, parse_rejects("history --chat-id 1 --end 2300-01-01T00:00:00Z"), "a year past 2200 is rejected");
}

// write_address_book creates an address book like the Contacts app's, holding
// one person with a local number and an email, and one company card.
static void write_address_book(Arena *arena, String directory)
{
    must(dir_create_all(directory, 0755, nullptr) == ERR_OK ? SQLITE_OK : SQLITE_ERROR);
    sqlite3 *db;
    must(sqlite3_open(str_cstr(arena, str_format(arena, "%.*s/AddressBook-v22.abcddb", (int)directory.len, directory.data)), &db));
    must(sqlite3_exec(db,
                      "DROP TABLE IF EXISTS ZABCDRECORD; DROP TABLE IF EXISTS ZABCDPHONENUMBER;"
                      "DROP TABLE IF EXISTS ZABCDEMAILADDRESS;"
                      "CREATE TABLE ZABCDRECORD (Z_PK INTEGER PRIMARY KEY, ZFIRSTNAME TEXT, ZLASTNAME TEXT, ZORGANIZATION TEXT);"
                      "CREATE TABLE ZABCDPHONENUMBER (ZOWNER INTEGER, ZFULLNUMBER TEXT);"
                      "CREATE TABLE ZABCDEMAILADDRESS (ZOWNER INTEGER, ZADDRESS TEXT);"
                      "INSERT INTO ZABCDRECORD VALUES (1, 'Ola', 'Nordmann', NULL), (2, NULL, NULL, 'Example AS');"
                      "INSERT INTO ZABCDPHONENUMBER VALUES (1, '000 00 001'), (2, '+47 22 00 00 00');"
                      "INSERT INTO ZABCDEMAILADDRESS VALUES (1, 'Ola@Example.com');",
                      NULL, NULL, NULL));
    sqlite3_close(db);
}

// write_other_name renames Ola's card in directory, as an older account might have it.
static void write_other_name(Arena *arena, String directory)
{
    sqlite3 *db;
    must(sqlite3_open(str_cstr(arena, str_format(arena, "%.*s/AddressBook-v22.abcddb", (int)directory.len, directory.data)), &db));
    must(sqlite3_exec(db, "UPDATE ZABCDRECORD SET ZFIRSTNAME = 'Mamma', ZLASTNAME = NULL WHERE Z_PK = 1", NULL, NULL, NULL));
    sqlite3_close(db);
}

static void add_cards(Arena *arena, String directory, int count)
{
    sqlite3 *db;
    must(sqlite3_open(str_cstr(arena, str_format(arena, "%.*s/AddressBook-v22.abcddb", (int)directory.len, directory.data)), &db));
    for (int i = 0; i < count; i++) {
        must(sqlite3_exec(db, "INSERT INTO ZABCDRECORD (ZFIRSTNAME) VALUES ('Someone')", NULL, NULL, NULL));
    }
    sqlite3_close(db);
}

static void age_account(Arena *arena, String directory, int64_t days)
{
    String path = str_format(arena, "%.*s/AddressBook-v22.abcddb", (int)directory.len, directory.data);
    must(file_set_mtime(path, clock_wall_ns() - days * 86400 * 1000000000LL, nullptr) == ERR_OK ? SQLITE_OK : SQLITE_ERROR);
}

static void contact_names_are_weighed(Checks *checks, Arena *arena)
{
    const char *const accounts[] = { "out/addressbook-old/Sources/a", "out/addressbook-old/Sources/b",
                                     "out/addressbook-old/Sources/c" };
    for (size_t i = 0; i < 3; i++) {
        write_address_book(arena, S(accounts[i]));
    }
    write_other_name(arena, S(accounts[0]));
    age_account(arena, S(accounts[1]), 365);
    age_account(arena, S(accounts[2]), 365);
    Contacts *contacts = contacts_load(arena, S("out/addressbook-old"));
    check(checks, str_equal(contacts_name(contacts, arena, S("+4700000001")), S("Mamma")),
          "an account in use outvotes accounts unchanged for a year");

    const char *const sizes[] = { "out/addressbook-big/Sources/a", "out/addressbook-big/Sources/b",
                                  "out/addressbook-big/Sources/c" };
    for (size_t i = 0; i < 3; i++) {
        write_address_book(arena, S(sizes[i]));
    }
    write_other_name(arena, S(sizes[0]));
    add_cards(arena, S(sizes[0]), 3);
    contacts = contacts_load(arena, S("out/addressbook-big"));
    check(checks, str_equal(contacts_name(contacts, arena, S("+4700000001")), S("Mamma")),
          "an account with more cards outvotes two small ones");
}

static void contact_names_are_found(Checks *checks, Arena *arena)
{
    write_address_book(arena, S("out/addressbook/Sources/a"));
    write_address_book(arena, S("out/addressbook/Sources/b"));
    write_address_book(arena, S("out/addressbook/Sources/c"));
    write_other_name(arena, S("out/addressbook/Sources/a"));
    Contacts *contacts = contacts_load(arena, S("out/addressbook"));
    check(checks, str_equal(contacts_name(contacts, arena, S("+4700000001")), S("Ola Nordmann")),
          "a number stored without its country code finds the name most accounts give it");
    check(checks, str_equal(contacts_name(contacts, arena, S("ola@example.com")), S("Ola Nordmann")),
          "an email finds the contact whatever its case");
    check(checks, str_equal(contacts_name(contacts, arena, S("+4722000000")), S("Example AS")),
          "a company card is named by its organization");
    check(checks, contacts_name(contacts, arena, S("+4799999999")).len == 0, "an unknown handle has no name");

    String number[] = { S("+4700000001") };
    String email[] = { S("ola@example.com") };
    String stranger[] = { S("+4799999999") };
    int64_t ids[] = { 1, 2, 3, 4, 5, 6 };
    Chat chats[] = {
        { .id = 1, .ids = &ids[0], .id_count = 1, .participants = { email, 1, 1 } },
        { .id = 2, .ids = &ids[1], .id_count = 1, .participants = { stranger, 1, 1 } },
        { .id = 3, .ids = &ids[2], .id_count = 1, .participants = { number, 1, 1 } },
        { .id = 4, .ids = &ids[3], .id_count = 1, .named = true, .participants = { number, 1, 1 } },
        { .id = 5, .ids = &ids[4], .id_count = 1, .participants = { number, 1, 1 } },
        { .id = 6, .ids = &ids[5], .id_count = 1, .participants = { stranger, 1, 1 } },
    };
    size_t chat_count = 6;
    contacts_merge_chats(contacts, arena, chats, &chat_count);
    check(checks, chat_count == 3 && chats[0].id == 1 && chats[0].id_count == 3 && chats[0].ids[1] == 3 && chats[0].ids[2] == 5,
          "a person's chats by number and email merge into the newest");
    check(checks, chat_count == 3 && chats[1].id == 2 && chats[1].id_count == 2, "chats with one unknown number merge");
    check(checks, chat_count == 3 && chats[2].id == 4 && chats[2].id_count == 1, "a named chat stays apart");
    check(checks, contacts_chat_with_id(chats, chat_count, 5) == &chats[0], "a merged chat is found by any of its ids");
    chats[0].name = contacts_chat_name(contacts, arena, &chats[0]);
    check(checks,
          contacts_chat_named(chats, chat_count, S("Ola Nordmann")) == &chats[0] &&
              contacts_chat_named(chats, chat_count, S("Nobody")) == nullptr,
          "a person's chat is found by their contact name");

    String group[] = { S("+4700000001"), S("+4799999999") };
    Chat unnamed = { .name = S("4a2c0101d4394272"), .participants = { group, 2, 2 } };
    check(checks, str_equal(contacts_chat_name(contacts, arena, &unnamed), S("Ola Nordmann, +4799999999")),
          "a chat without a name is named after its participants");
    Chat named = { .name = S("Hiking"), .named = true, .participants = { group, 2, 2 } };
    check(checks, str_equal(contacts_chat_name(contacts, arena, &named), S("Hiking")), "a named chat keeps its name");
    check(checks, contacts_name(contacts_load(arena, S("out/no-addressbook")), arena, S("+4700000001")).len == 0,
          "a missing address book gives no names");
}

// Shown is the full-screen view of a fixture on a screen, read by its loader.
typedef struct Shown {
    Arena *arena;
    ChatDbFixture *writer;
    ChatDb *db;
    View *view;
    Screen *screen;
} Shown;

static void ignore_ready(void *context)
{
}

// load shows the next count things the loader reads, and returns whether they came.
static bool load(Shown *shown, int count)
{
    for (int i = 0; i < count; i++) {
        const Loaded *loaded = loader_take(shown->view->loader, 5000);
        if (loaded == nullptr) {
            return false;
        }
        show_loaded(shown->view, loaded);
    }
    return true;
}

static void draw(Shown *shown, int width, int height)
{
    if (width != screen_width(shown->screen) || height != screen_height(shown->screen)) {
        screen_resize(shown->screen, width, height);
    }
    view_draw(shown->screen, shown->view);
}

// open_shown shows the fixture's chats and the first one's messages at 80x24.
static bool open_shown(Shown *shown, Arena *arena, const char *path)
{
    *shown = (Shown){ .arena = arena, .writer = open_fixture(arena, path), .screen = screen_create(COLOR_DEPTH_16) };
    shown->view = view_create(arena, COLOR_DEPTH_16);
    const Contacts *contacts = contacts_load(arena, S("out/no-addressbook"));
    bool opened = chatdb_open(arena, S(path), &shown->db, nullptr) == ERR_OK &&
                  loader_start(shown->db, contacts, ignore_ready, nullptr, &shown->view->loader, nullptr) == ERR_OK &&
                  load(shown, 2);
    draw(shown, 80, 24);
    return opened;
}

static void close_shown(Shown *shown)
{
    loader_stop(shown->view->loader);
    chatdb_close(shown->db);
    chatdb_fixture_close(shown->writer);
    view_destroy(shown->view);
    screen_destroy(shown->screen);
}

// press gives the view what a terminal sends for keys, and draws.
static void press(Shown *shown, const char *keys)
{
    String bytes = S(keys);
    while (bytes.len > 0) {
        Event event;
        size_t used;
        input_decode(bytes, true, &event, &used);
        bytes = str_slice(bytes, used, bytes.len);
        view_handle(shown->view, &event);
    }
    view_draw(shown->screen, shown->view);
}

// picture is the screen's characters, each row ended by a newline without the
// spaces before it.
static String picture(Shown *shown)
{
    StringBuilder out = str_builder_create(shown->arena, 4096);
    for (int y = 0; y < screen_height(shown->screen); y++) {
        StringBuilder row = str_builder_create(shown->arena, 256);
        for (int x = 0; x < screen_width(shown->screen); x++) {
            char bytes[UTF8_MAX_BYTES];
            str_builder_append(&row, screen_cell_text(shown->screen, screen_cell(shown->screen, x, y), bytes));
        }
        String line = str_builder_finish(&row);
        while (line.len > 0 && line.data[line.len - 1] == ' ') {
            line.len--;
        }
        str_builder_append(&out, line);
        str_builder_append_char(&out, '\n');
    }
    return str_builder_finish(&out);
}

static bool shows(Shown *shown, const char *text)
{
    return str_contains(picture(shown), S(text));
}

static bool is_draft(const Shown *shown, const char *text)
{
    return str_equal(tui_text_string(&shown->view->composer.text), S(text));
}

static const char WIDE_PICTURE[] =
    "┏┫ Chats ┣━━━━━━━┫ 1/2 ┣━┓┌┤ +4700000001 ├─────────────────────────────┤ 2/2 ├─┐\n"
    "┃>• +4700000001          ┃│                                                    │\n"
    "┃   Hiking               ┃│                                                    │\n"
    "┃                        ┃│                                                    │\n"
    "┃                        ┃│                                                    │\n"
    "┃                        ┃│                                                    │\n"
    "┃                        ┃│                                                    │\n"
    "┃                        ┃│                                                    │\n"
    "┃                        ┃│                                                    │\n"
    "┃                        ┃│                                                    │\n"
    "┃                        ┃│                                                    │\n"
    "┃                        ┃│                                                    │\n"
    "┃                        ┃│                                                    │\n"
    "┃                        ┃│                                                    │\n"
    "┃                        ┃│                                                    │\n"
    "┃                        ┃│                                                    │\n"
    "┃                        ┃│                                                    │\n"
    "┃                        ┃│ • 00:01 +4700000001 Hi [❤️ +4700000001]            │\n"
    "┃                        ┃│   00:03 me Blåbærsyltetøy på Ærø read              │\n"
    "┃                        ┃└────────────────────────────────────────────────────┘\n"
    "┃                        ┃┌┤ To +4700000001 ├──────────────────────────────────┐\n"
    "┃                        ┃│                                                    │\n"
    "┗━━━━━━━━━━━━━━━━━━━━━━━━┛└────────────────────────────────────────────────────┘\n"
    " ↑↓ move  enter write  tab pane  / filter  q quit  ? help\n";

static const char SMALL_PICTURE[] =
    "┌┤ Chats ├─┤ 1/2 ├─┐┌┤ +4700000001 ├───────────────┤ 2/2 ├─┐\n"
    "│>  +4700000001    ││                                      │\n"
    "│   Hiking         ││                                      │\n"
    "│                  ││                                      │\n"
    "│                  ││                                      │\n"
    "│                  ││ • 00:01 +4700000001 Hi [❤️ +47000000 │\n"
    "│                  ││ 01]                                  │\n"
    "│                  ││   00:03 me Blåbærsyltetøy på Ærø rea │\n"
    "│                  ││ d                                    │\n"
    "│                  │└──────────────────────────────────────┘\n"
    "│                  │┏┫ To +4700000001 ┣━━━━━━━━━━━━━━━━━━━━┓\n"
    "│                  │┃ Hei på                               ┃\n"
    "│                  │┃ deg█                                 ┃\n"
    "└──────────────────┘┗━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━┛\n"
    " enter send  esc chats  tab pane  pgup scroll  ctrl-c quit\n";

static void tui_says_it_is_loading(Checks *checks, Arena *arena)
{
    Shown shown = { .arena = arena, .view = view_create(arena, COLOR_DEPTH_NONE), .screen = screen_create(COLOR_DEPTH_NONE) };
    draw(&shown, 80, 24);
    check(checks, shows(&shown, "┃ Loading chats…") && shows(&shown, " Loading messages…"),
          "the view says what it is loading until it has come");
    view_destroy(shown.view);
    screen_destroy(shown.screen);
}

static void tui_is_drawn(Checks *checks, Arena *arena)
{
    Shown shown;
    check(checks, open_shown(&shown, arena, "out/tui_drawn.db"), "the loader reads the chats and the first one's messages");
    check(checks, str_equal(picture(&shown), S(WIDE_PICTURE)), "the view shows chats, messages, the message box and keys");
    press(&shown, "\r");
    press(&shown, "\x1b[200~Hei på\ndeg\x1b[201~");
    draw(&shown, 60, 15);
    check(checks, str_equal(picture(&shown), S(SMALL_PICTURE)),
          "at its smallest size the view still shows every pane, and the message box grows");
    draw(&shown, 59, 15);
    check(checks, shows(&shown, "Terminal too small: need 60×15, have 59×15\n"), "a smaller terminal says what is needed");
    draw(&shown, 60, 15);
    check(checks, str_equal(picture(&shown), S(SMALL_PICTURE)), "the view comes back when there is room again");
    close_shown(&shown);
}

static void tui_moves_through_chats(Checks *checks, Arena *arena)
{
    Shown shown;
    open_shown(&shown, arena, "out/tui_chats.db");
    press(&shown, "k");
    check(checks, shows(&shown, "┫ 1/2 ┣"), "up on the first chat stays");
    press(&shown, "j");
    check(checks, load(&shown, 1) && shown.view->shown_chat == 2, "down loads the next chat's messages");
    press(&shown, "j");
    check(checks, shows(&shown, "┫ 2/2 ┣") && shows(&shown, "┤ Hiking ├") && shows(&shown, "┤ To Hiking ├"),
          "down on the last chat stays, and the panes name it");
    press(&shown, "g");
    check(checks, load(&shown, 1) && !shown.view->unread[0], "moving to a chat clears its unread mark");

    press(&shown, "/HIK");
    check(checks, load(&shown, 1) && shows(&shown, "┤ 1/1 ├") && shows(&shown, " Filter chats: HIK█"),
          "a filter keeps the chats whose names hold it, whatever the case");
    press(&shown, "x");
    check(checks, shows(&shown, "No chats match “HIKx”."), "a filter nothing matches says so");
    press(&shown, "\x1b");
    check(checks, shows(&shown, "┫ 2/2 ┣") && shows(&shown, "? help"), "escape clears the filter and keeps the chat");

    press(&shown, "?");
    check(checks, shows(&shown, "┫ Help ┣") && shows(&shown, "Filter by name"), "? shows the pane's keys");
    press(&shown, "q");
    check(checks, !shows(&shown, "┫ Help ┣") && shown.view->ending == END_NONE, "q in the help closes the help");
    press(&shown, "q");
    check(checks, shown.view->ending == END_QUIT, "q in the chats quits");
    close_shown(&shown);
}

static void tui_takes_clicks(Checks *checks, Arena *arena)
{
    Shown shown;
    open_shown(&shown, arena, "out/tui_clicks.db");
    View *view = shown.view;
    press(&shown, "\x1b[<0;6;3M");
    check(checks, load(&shown, 1) && view->shown_chat == 2 && has_focus(view, view->chat_list), "a click on a chat opens it");
    press(&shown, "\x1b[<0;40;22M");
    check(checks, has_focus(view, view->composer.element), "a click in the message box writes there");
    press(&shown, "\x1b[<0;40;5M");
    check(checks, has_focus(view, view->message_list), "a click on the messages goes to them");
    close_shown(&shown);
}

static void tui_takes_a_message(Checks *checks, Arena *arena)
{
    Shown shown;
    open_shown(&shown, arena, "out/tui_message.db");
    press(&shown, "\r \r");
    check(checks, shown.view->job == nullptr && is_draft(&shown, " "), "enter sends nothing blank");
    press(&shown, "\x15Hæ der!\x7f\x17q");
    check(checks, is_draft(&shown, "Hæ q") && shown.view->ending == END_NONE, "q is typed, and readline's keys edit");
    press(&shown, "\x01> \x05\x1b[200~a\r\nb\x1b[201~");
    check(checks, shown.view->job == nullptr && is_draft(&shown, "> Hæ qa\nb"), "a pasted newline does not send");

    press(&shown, "\x1b");
    press(&shown, "q");
    check(checks, shown.view->ending == END_NONE && shows(&shown, "Quit and discard the message you wrote? [y/N]"),
          "quitting with a message written asks first");
    press(&shown, "\r");
    check(checks, shown.view->ending == END_NONE && is_draft(&shown, "> Hæ qa\nb"), "enter at the question stays");
    press(&shown, "q");
    press(&shown, "y");
    check(checks, shown.view->ending == END_QUIT, "y quits");
    press(&shown, "\x03");
    check(checks, shown.view->ending == END_INTERRUPTED, "ctrl-c quits at once");
    close_shown(&shown);
}

// An empty text is refused before osascript runs, so nothing is sent.
static void tui_reports_a_failed_send(Checks *checks, Arena *arena)
{
    Shown shown;
    open_shown(&shown, arena, "out/tui_failed.db");
    Arena *job_arena = arena_create(0);
    SendJob *job = arena_push(job_arena, sizeof *job);
    *job = (SendJob){ .arena = job_arena, .name = S("Ola"), .guid = S("iMessage;-;+4700000001") };
    shown.view->job = job;
    draw(&shown, 80, 24);
    check(checks, shows(&shown, "┤ sending… ├"), "the message box says a message is being sent");
    bool started = thread_start(&job->thread, run_send, job, nullptr) == ERR_OK;
    for (int i = 0; i < 5000 && started && !atomic_load(&job->done); i++) {
        clock_sleep_ms(1);
    }
    finish_send(shown.view);
    draw(&shown, 80, 24);
    check(checks, shows(&shown, " error: not sent to Ola: a text is needed\n") && shown.view->job == nullptr,
          "a failed send says why");
    press(&shown, "k");
    check(checks, !shows(&shown, "error:") && shows(&shown, "? help"), "the error goes at the next key");
    close_shown(&shown);
}

static void tui_follows_new_messages(Checks *checks, Arena *arena)
{
    Shown shown;
    open_shown(&shown, arena, "out/tui_follow.db");
    for (int i = 10; i < 50; i++) {
        char text[32];
        snprintf(text, sizeof text, "nr. %d", i);
        chatdb_fixture_add(shown.writer, (FixtureMessage){ .id = i, .chat = 1, .text = text, .handle = 1, .seconds = 1000 + i });
    }
    while (shown.view->message_count < 42 && load(&shown, 1)) {
    }
    press(&shown, "\t");
    check(checks, shows(&shown, "nr. 49") && shows(&shown, "┫ 42/42 ┣"), "a view at the newest message follows new ones");

    press(&shown, "kk");
    chatdb_fixture_add(shown.writer, (FixtureMessage){ .id = 60, .chat = 1, .text = "\x1b[2Jred", .handle = 1, .seconds = 2000 });
    bool loaded = load(&shown, 2);
    press(&shown, "");
    check(checks, loaded && !shows(&shown, "nr. 48") && shows(&shown, "nr. 47") && shows(&shown, "┫ 40/43 ┣"),
          "a view scrolled up stays at its message");
    press(&shown, "G");
    check(checks, shows(&shown, "+4700000001 ^[[2Jred"), "control characters in a message are shown, not acted on");

    press(&shown, "/NR. 3");
    press(&shown, "\r");
    check(checks, shows(&shown, "nr. 39") && !shows(&shown, "nr. 40"), "a search goes to the newest match");
    press(&shown, "n");
    check(checks, shows(&shown, "nr. 38") && !shows(&shown, "nr. 39"), "n goes to an older match");
    press(&shown, "NN");
    check(checks, shows(&shown, "No newer match"), "a search past the last match says so");

    chatdb_fixture_add(shown.writer, (FixtureMessage){ .id = 61, .chat = 2, .text = "Tur?", .handle = 2, .seconds = 3000 });
    loaded = load(&shown, 2);
    press(&shown, "");
    check(checks, loaded && shows(&shown, "│ • Hiking") && shows(&shown, "│>• +4700000001") && shows(&shown, "┤ 2/2 ├"),
          "a message in another chat marks it and moves it up, and the open chat stays selected");
    close_shown(&shown);
}

static void tui_links_urls_and_files(Checks *checks, Arena *arena)
{
    Shown shown;
    open_shown(&shown, arena, "out/tui_links.db");
    String photo = path_absolute(arena, S("out/link photo.heic"));
    check(checks, file_write_all(photo, S("heic"), 0644, nullptr) == ERR_OK, "the photo is on disk");
    chatdb_fixture_add(shown.writer, (FixtureMessage){ .id = 10, .chat = 1, .text = "See https://example.com/a?b=1.",
                                                       .handle = 1, .seconds = 200 });
    chatdb_fixture_add(shown.writer, (FixtureMessage){ .id = 11, .chat = 1, .text = "", .attachment = str_cstr(arena, photo),
                                                       .handle = 1, .seconds = 201 });
    chatdb_fixture_add(shown.writer,
                       (FixtureMessage){ .id = 12, .chat = 1, .text = "Preview",
                                         .attachment = "/x.pluginPayloadAttachment",
                                         .handle = 1, .seconds = 202 });
    while (shown.view->message_count < 5 && load(&shown, 1)) {
    }
    draw(&shown, 120, 30);
    StringBuilder rendered = str_builder_create(arena, 8192);
    screen_render(shown.screen, &rendered);
    String terminal = str_builder_finish(&rendered);
    check(checks, str_contains(terminal, S("\x1b]8;;https://example.com/a?b=1\x1b\\https://example.com/a?b=1\x1b]8;;")),
          "a URL in a message links to itself, without the full stop after it");
    check(checks,
          str_contains(terminal, str_format(arena, "\x1b]8;;file://%s/link%%20photo.heic\x1b\\photo.heic\x1b]8;;",
                                            str_cstr(arena, path_absolute(arena, S("out"))))),
          "an attachment on disk shows its name, linked to its file");
    check(checks, shows(&shown, "+4700000001 Preview") && !shows(&shown, "pluginPayloadAttachment"),
          "a link preview's file is left out");
    close_shown(&shown);
}

// RED_OVER_BLUE is a PNG two pixels wide and four high: two rows of red over two of blue.
static const String RED_OVER_BLUE = { "\x89\x50\x4e\x47\x0d\x0a\x1a\x0a\x00\x00\x00\x0d\x49\x48\x44\x52\x00\x00\x00\x02\x00\x00\x00\x04\x08\x02\x00\x00\x00\x2b\x8d\x79\x6e\x00\x00\x00\x13\x49\x44\x41\x54\x78\xda\x63\xf8\xcf\xc0\x00\x44\x0c\x50\x0a\xce\x00\x51\x00\x6f\xac\x07\xf9\x94\x7d\x27\x06\x00\x00\x00\x00\x49\x45\x4e\x44\xae\x42\x60\x82", 76 };

// write_red_over_blue puts RED_OVER_BLUE in a file and returns its path.
static String write_red_over_blue(Arena *arena)
{
    String path = path_absolute(arena, S("out/red over blue.png"));
    Error written = file_write_all(path, RED_OVER_BLUE, 0644, nullptr);
    return written == ERR_OK ? path : S("");
}

// TWO_FRAMES is a GIF four pixels square: red for 50 ms, then blue over its
// top left quarter for 200 ms.
static const String TWO_FRAMES = { "\x47\x49\x46\x38\x39\x61\x04\x00\x04\x00\x91\x00\x00\xff\x00\x00\x00\x00\xff\x00\x00\x00\xff\xff\xff\x21\xff\x0b\x4e\x45\x54\x53\x43\x41\x50\x45\x32\x2e\x30\x03\x01\x00\x00\x00\x21\xf9\x04\x04\x05\x00\x00\x00\x2c\x00\x00\x00\x00\x04\x00\x04\x00\x00\x02\x0a\x04\x08\x10\x20\x40\x80\x00\x01\x02\x05\x00\x21\xf9\x04\x04\x14\x00\x00\x00\x2c\x00\x00\x00\x00\x02\x00\x02\x00\x00\x02\x03\x4c\x98\x14\x00\x3b", 100 };

static String write_two_frames(Arena *arena)
{
    String path = path_absolute(arena, S("out/two frames.gif"));
    Error written = file_write_all(path, TWO_FRAMES, 0644, nullptr);
    return written == ERR_OK ? path : S("");
}

static bool is_near(uint8_t value, uint8_t wanted)
{
    return value > wanted ? value - wanted <= 2 : wanted - value <= 2;
}

static void thumbnails_are_upright_rgb(Checks *checks, Arena *arena)
{
    Thumbnail thumbnail = { 0 };
    bool decoded = thumbnail_decode(arena, str_cstr(arena, write_red_over_blue(arena)), 64, 1 << 20, &thumbnail);
    const uint8_t *first = decoded ? thumbnail.frames[0] : nullptr;
    check(checks,
          decoded && thumbnail.width == 2 && thumbnail.height == 4 && thumbnail.frame_count == 1 &&
              is_near(first[0], 255) && is_near(first[2], 0) && is_near(first[3 * 7], 0) && is_near(first[3 * 7 + 2], 255),
          "a picture is decoded upright, as RGB");
    decoded = thumbnail_decode(arena, str_cstr(arena, write_two_frames(arena)), 64, 1 << 20, &thumbnail);
    const uint8_t *second = decoded && thumbnail.frame_count == 2 ? thumbnail.frames[1] : nullptr;
    check(checks,
          second != nullptr && thumbnail.delays_ms[0] == 50 && thumbnail.delays_ms[1] == 200 && is_near(second[2], 255) &&
              is_near(second[3 * 15], 255),
          "an animation's frames are decoded whole, each with its delay");
    check(checks, !thumbnail_decode(arena, "out/tui_links.db", 64, 1 << 20, &thumbnail), "a file that is no picture is not");
}

static void videos_are_read_upright(Checks *checks, Arena *arena)
{
    enum { SIDE = 8 };
    int width = 0;
    int height = 0;
    Video *video = video_open("tests/fixtures/red-blue.mov", SIDE, 100, &width, &height);
    uint8_t rgb[SIDE * SIDE * 3];
    size_t frames = 0;
    bool red_first = false;
    int64_t at_ms = -1;
    while (video != nullptr && width * height <= SIDE * SIDE && video_read(video, rgb, &at_ms)) {
        red_first = frames == 0 ? is_near(rgb[0], 255) && is_near(rgb[2], 0) : red_first;
        frames++;
    }
    video_close(video);
    check(checks,
          width == SIDE && height == SIDE && frames == 5 && at_ms == 400 && red_first && is_near(rgb[0], 0) &&
              is_near(rgb[2], 255),
          "a video is read scaled down, a frame every 100 ms, red and then blue");
    check(checks, video_open("out/tui_links.db", SIDE, 100, &width, &height) == nullptr, "a file that is no video is not");
    Thumbnail poster = { 0 };
    check(checks,
          decode_picture(arena, "tests/fixtures/red-blue.mov", 64, &poster) && poster.frame_count == 1 &&
              poster.width == 16 && is_near(poster.frames[0][0], 255),
          "a video's picture is its first frame");
}

// frame_at waits for the frame playing shows at now_ms to be number.
static const VideoFrame *frame_at(Playing *playing, int64_t now_ms, uint64_t number, int64_t *next_ms)
{
    const VideoFrame *frame = nullptr;
    for (int i = 0; i < 5000; i++) {
        frame = playing_frame(playing, now_ms, next_ms);
        if (frame != nullptr && frame->number == number) {
            return frame;
        }
        clock_sleep_ms(1);
    }
    return frame;
}

static void videos_play(Checks *checks, Arena *arena)
{
    Playing *playing;
    check(checks, playing_start(S("tests/fixtures/red-blue.mov"), 8, ignore_ready, nullptr, &playing, nullptr) == ERR_OK,
          "a video starts playing");
    // At 66 ms, the fixture's 12 frames a second are read at 0, 132, 198, 264, 396 and 462 ms.
    int64_t next_ms;
    const VideoFrame *first = frame_at(playing, 1000, 0, &next_ms);
    check(checks, first != nullptr && first->number == 0 && is_near(first->rgb[0], 255),
          "a video's first frame shows when it comes");
    const VideoFrame *red = frame_at(playing, 1263, 2, &next_ms);
    bool red_until_due = red != nullptr && red->number == 2 && is_near(red->rgb[0], 255) && next_ms == 1264;
    const VideoFrame *blue = frame_at(playing, 1264, 3, &next_ms);
    check(checks, red_until_due && blue != nullptr && blue->number == 3 && is_near(blue->rgb[2], 255),
          "each frame shows at its time into the video");
    const VideoFrame *last = frame_at(playing, 1462, 5, &next_ms);
    bool ended = false;
    for (int i = 0; i < 5000 && !(ended = playing_ended(playing, 1462 + VIDEO_FRAME_MS)); i++) {
        clock_sleep_ms(1);
    }
    check(checks, last != nullptr && last->number == 5 && !playing_ended(playing, 1462 + VIDEO_FRAME_MS - 1) && ended,
          "a video ends a frame's time after its last frame shows");
    playing_stop(playing);
    check(checks, playing_start(S("out/tui_links.db"), 8, ignore_ready, nullptr, &playing, nullptr) == ERR_OK, "a file that is no video starts too");
    ended = false;
    for (int i = 0; i < 5000 && !(ended = playing_ended(playing, 0)); i++) {
        clock_sleep_ms(1);
    }
    check(checks, ended && playing_frame(playing, 0, &next_ms) == nullptr, "and ends with no frame");
    playing_stop(playing);
    (void)arena;
}

// image_cells is how many of the screen's cells show a picture.
static int image_cells(Shown *shown)
{
    int cells = 0;
    for (int y = 0; y < screen_height(shown->screen); y++) {
        for (int x = 0; x < screen_width(shown->screen); x++) {
            cells += screen_cell(shown->screen, x, y)->image != 0;
        }
    }
    return cells;
}

static void tui_shows_pictures(Checks *checks, Arena *arena)
{
    Shown shown;
    open_shown(&shown, arena, "out/tui_pictures.db");
    String photo = write_red_over_blue(arena);
    chatdb_fixture_add(shown.writer, (FixtureMessage){ .id = 10, .chat = 1, .text = "Look",
                                                       .attachment = str_cstr(arena, photo), .handle = 1,
                                                       .seconds = 200 });
    while (shown.view->message_count < 3 && load(&shown, 1)) {
    }
    View *view = shown.view;
    view->pictures_shown = true;
    view->cell = (TuiSize){ 8, 16 };
    check(checks, pictures_start(ignore_ready, nullptr, &view->pictures, nullptr) == ERR_OK, "the pictures' thread starts");
    draw(&shown, 80, 24);
    String waiting = str_concat(arena, S("Look photo.heic                │\n"),
                                str_concat(arena, str_repeat(arena, S("┃                        ┃│                                                    │\n"), 8),
                                           S("┃                        ┃└")));
    check(checks, str_contains(picture(&shown), waiting), "a picture being decoded takes its lines");
    for (int i = 0; i < 5000 && !pictures_take(view->pictures); i++) {
        clock_sleep_ms(1);
    }
    element_invalidate(view->message_list, WORK_PAINT);
    draw(&shown, 80, 24);
    StringBuilder rendered = str_builder_create(arena, 8192);
    screen_render(shown.screen, &rendered);
    check(checks, image_cells(&shown) == 8 * 8 && str_contains(str_builder_finish(&rendered), S("\x1b_Ga=T,")),
          "a decoded picture shows under its message, sent in kitty's protocol");
    pictures_stop(view->pictures);
    view->pictures = nullptr;
    close_shown(&shown);
}

// rendered is what the terminal is sent for the screen as it now is.
static String rendered(Shown *shown)
{
    StringBuilder out = str_builder_create(shown->arena, 8192);
    screen_render(shown->screen, &out);
    return str_builder_finish(&out);
}

static void tui_shows_videos(Checks *checks, Arena *arena)
{
    Shown shown;
    open_shown(&shown, arena, "out/tui_videos.db");
    chatdb_fixture_add(shown.writer, (FixtureMessage){ .id = 10, .chat = 1, .text = "Watch",
                                                       .attachment = "tests/fixtures/red-blue.mov",
                                                       .attachment_type = "video/quicktime", .handle = 1,
                                                       .seconds = 200 });
    while (shown.view->message_count < 3 && load(&shown, 1)) {
    }
    View *view = shown.view;
    view->pictures_shown = true;
    view->cell = (TuiSize){ 8, 16 };
    bool started = pictures_start(ignore_ready, nullptr, &view->pictures, nullptr) == ERR_OK;
    draw(&shown, 80, 24);
    for (int i = 0; started && i < 5000 && !pictures_take(view->pictures); i++) {
        clock_sleep_ms(1);
    }
    element_invalidate(view->message_list, WORK_PAINT);
    draw(&shown, 80, 24);
    check(checks, started && image_cells(&shown) > 0, "a video shows its first frame under its message");
    check(checks, str_contains(picture(&shown), S(" ▶ ")) && str_contains(rendered(&shown), S(",z=-1073741825,")),
          "a video shows a play badge over its first frame, which lies under it");
    pictures_stop(view->pictures);
    view->pictures = nullptr;
    close_shown(&shown);
}

// click_picture clicks the first cell of the screen that shows a picture.
static void click_picture(Shown *shown)
{
    for (int y = 0; y < screen_height(shown->screen); y++) {
        for (int x = 0; x < screen_width(shown->screen); x++) {
            if (screen_cell(shown->screen, x, y)->image != 0) {
                press(shown, str_cstr(shown->arena, str_format(shown->arena, "\x1b[<0;%d;%dM", x + 1, y + 1)));
                return;
            }
        }
    }
}

// sent_frame waits for the picture to be sent again.
static bool sent_frame(Shown *shown)
{
    for (int i = 0; i < 5000; i++) {
        pictures_take(shown->view->pictures);
        element_invalidate(shown->view->message_list, WORK_PAINT);
        draw(shown, 80, 24);
        if (str_contains(rendered(shown), S("\x1b_Ga=T,"))) {
            return true;
        }
        clock_sleep_ms(1);
    }
    return false;
}

static void tui_plays_videos(Checks *checks, Arena *arena)
{
    Shown shown;
    open_shown(&shown, arena, "out/tui_playing.db");
    chatdb_fixture_add(shown.writer, (FixtureMessage){ .id = 10, .chat = 1, .text = "Watch",
                                                       .attachment = "tests/fixtures/red-blue.mov",
                                                       .attachment_type = "video/quicktime", .handle = 1,
                                                       .seconds = 200 });
    while (shown.view->message_count < 3 && load(&shown, 1)) {
    }
    View *view = shown.view;
    view->pictures_shown = true;
    view->cell = (TuiSize){ 8, 16 };
    bool started = pictures_start(ignore_ready, nullptr, &view->pictures, nullptr) == ERR_OK;
    tui_set_time(view->ui, 1000);
    check(checks, started && sent_frame(&shown), "a video's first frame is sent");
    draw(&shown, 80, 24);
    bool still = !str_contains(rendered(&shown), S("\x1b_Ga=T,"));
    click_picture(&shown);
    check(checks, still && sent_frame(&shown) && !str_contains(picture(&shown), S("▶")),
          "a click on a video plays it in place, with no badge");
    click_picture(&shown);
    bool stopped = sent_frame(&shown);
    tui_set_time(view->ui, 2000);
    draw(&shown, 80, 24);
    check(checks,
          stopped && !str_contains(rendered(&shown), S("\x1b_Ga=T,")) &&
              str_contains(picture(&shown), S(" ▶ ")),
          "a second click stops it, and its first frame shows again");
    pictures_stop(view->pictures);
    view->pictures = nullptr;
    close_shown(&shown);
}

static void tui_animates_pictures(Checks *checks, Arena *arena)
{
    Shown shown;
    open_shown(&shown, arena, "out/tui_animation.db");
    String gif = write_two_frames(arena);
    chatdb_fixture_add(shown.writer, (FixtureMessage){ .id = 10, .chat = 1, .text = "Haha",
                                                       .attachment = str_cstr(arena, gif), .handle = 1,
                                                       .seconds = 200 });
    while (shown.view->message_count < 3 && load(&shown, 1)) {
    }
    View *view = shown.view;
    view->pictures_shown = true;
    view->cell = (TuiSize){ 8, 16 };
    check(checks, pictures_start(ignore_ready, nullptr, &view->pictures, nullptr) == ERR_OK, "the pictures' thread starts");
    draw(&shown, 80, 24);
    for (int i = 0; i < 5000 && !pictures_take(view->pictures); i++) {
        clock_sleep_ms(1);
    }
    element_invalidate(view->message_list, WORK_PAINT);
    tui_set_time(view->ui, 1000);
    draw(&shown, 80, 24);
    bool first = str_contains(rendered(&shown), S("\x1b_Ga=T,"));
    tui_set_time(view->ui, 1040);
    draw(&shown, 80, 24);
    bool early = str_contains(rendered(&shown), S("\x1b_Ga=T,"));
    tui_set_time(view->ui, 1050);
    draw(&shown, 80, 24);
    check(checks, first && !early && str_contains(rendered(&shown), S("\x1b_Ga=T,")),
          "a GIF's next frame is sent when the one before has shown for its delay");
    pictures_stop(view->pictures);
    view->pictures = nullptr;
    close_shown(&shown);
}

static void tui_text_is_fitted(Checks *checks, Arena *arena)
{
    check(checks, str_equal(one_line(arena, S("O\x1b[31mla\nog\tA\xcc\x8ase")), S("O^[[31mla og Åse")),
          "a name is on one line, its control characters shown");
    check(checks, str_equal(fit(arena, S("Blåbær"), 6), S("Blåbær")) && str_equal(fit(arena, S("Blåbær"), 5), S("Blåb…")),
          "a name too long ends in an ellipsis");
}

static void output_is_formatted(Checks *checks, Arena *arena)
{
    String participants[] = { S("+4700000001"), S("friend@example.com") };
    Chat hiking = { .id = 2, .name = S("Hik\"ing"), .named = true, .identifier = S("chat42"),
                    .guid = S("iMessage;+;chat42"), .service = S("iMessage"),
                    .participants = { participants, 2, 2 }, .last_message_ms = 1700000000123, .unread_count = 1 };
    check(checks,
          str_equal(cli_format_chat(arena, &hiking, false),
                    S("[2] Hik\"ing (chat42) last=2023-11-14T22:13:20.123Z\n")),
          "a chat as text is imsg's line");
    check(checks,
          str_equal(cli_format_chat(arena, &hiking, true),
                    S("{\"id\":2,\"name\":\"Hik\\\"ing\",\"identifier\":\"chat42\",\"service\":\"iMessage\","
                      "\"last_message_at\":\"2023-11-14T22:13:20.123Z\",\"guid\":\"iMessage;+;chat42\","
                      "\"display_name\":\"Hik\\\"ing\",\"is_group\":true,"
                      "\"participants\":[\"+4700000001\",\"friend@example.com\"],\"unread_count\":1}\n")),
          "a chat as JSON has imsg's fields, leaving out strings it does not have");
    Chat ola = { .id = 1, .name = S("Ola"), .identifier = S("+4700000001"), .guid = S("iMessage;-;+4700000001"),
                 .account_id = S("acct-1") };
    check(checks, str_contains(cli_format_chat(arena, &ola, true), S("{\"id\":1,\"name\":\"+4700000001\",")) &&
                      str_contains(cli_format_chat(arena, &ola, true),
                                   S("\"display_name\":\"\",\"contact_name\":\"Ola\",\"is_group\":false")) &&
                      str_contains(cli_format_chat(arena, &ola, true), S("\"account_id\":\"acct-1\"")),
          "a 1:1 chat as JSON is named by its identifier, with an empty display name, its contact name and account fields");

    Message mine = { .id = 9, .chat_id = 2, .guid = S("msg-9"), .sent_ms = 1700000000000, .from_me = true,
                     .destination_caller_id = S("me@example.com"), .text = S("a\nb 👍"), .read = true };
    check(checks,
          str_equal(cli_format_message(arena, &mine, &hiking, true, false),
                    S("{\"id\":9,\"chat_id\":2,\"chat_identifier\":\"chat42\",\"chat_guid\":\"iMessage;+;chat42\","
                      "\"chat_name\":\"Hik\\\"ing\",\"participants\":[\"+4700000001\",\"friend@example.com\"],"
                      "\"is_group\":true,\"guid\":\"msg-9\",\"destination_caller_id\":\"me@example.com\","
                      "\"sender\":\"me@example.com\",\"is_from_me\":true,\"text\":\"a\\nb 👍\","
                      "\"created_at\":\"2023-11-14T22:13:20.000Z\",\"attachments\":[],\"reactions\":[]}\n")),
          "a sent message as JSON is from your handle and has no read fields");
    check(checks,
          str_equal(cli_format_message(arena, &mine, &hiking, false, false),
                    S("2023-11-14T22:13:20.000Z [sent] me@example.com: a\nb 👍\n")),
          "a sent message as text is imsg's line");

    Chat hostile_chat = { .id = 3, .name = S("x\x1b]0;title\x07"), .identifier = S("chat3") };
    Message hostile = { .sender = S("+4700000001"), .text = S("\x1b[2Jred\r\xc2\x9b\x7f") };
    check(checks,
          str_ends_with(cli_format_message(arena, &hostile, &hostile_chat, false, false),
                        S(": ^[[2Jred^M�^?\n")) &&
              str_starts_with(cli_format_chat(arena, &hostile_chat, false), S("[3] x^[]0;title^G (chat3)")),
          "control characters in text are shown, not left for the terminal to act on");

    Reaction love = { .id = 12, .emoji = S("❤️"), .type = S("love"), .sender = S("+4700000001"),
                      .sender_name = S("Ola"), .sent_ms = 1700000001000 };
    Attachment photo = { .path = S("/a/photo.heic"), .filename = S("~/a/photo.heic"), .transfer_name = S("photo.heic"),
                         .uti = S("public.heic"), .mime_type = S("image/heic"), .total_bytes = 2048, .missing = true };
    Message received = { .id = 10, .chat_id = 2, .guid = S("msg-10"), .sent_ms = 1700000000000,
                         .sender = S("+4700000001"), .sender_name = S("Ola"), .text = S("Look"),
                         .attachments = &photo, .attachment_count = 1, .reactions = &love, .reaction_count = 1,
                         .read = true, .read_ms = 1700000002000, .edited_ms = 1700000003000,
                         .thread_originator_guid = S("msg-1") };
    String json = cli_format_message(arena, &received, &hiking, true, false);
    check(checks,
          str_contains(json, S("\"guid\":\"msg-10\",\"reply_to_guid\":\"msg-1\",\"thread_originator_guid\":\"msg-1\","
                               "\"sender\":\"+4700000001\",\"sender_name\":\"Ola\",\"is_from_me\":false,\"text\":\"Look\"")),
          "a received message as JSON names its sender and the thread it replies to");
    check(checks,
          str_contains(json, S("\"attachments\":[{\"filename\":\"~/a/photo.heic\",\"transfer_name\":\"photo.heic\","
                               "\"uti\":\"public.heic\",\"mime_type\":\"image/heic\",\"total_bytes\":2048,"
                               "\"is_sticker\":false,\"original_path\":\"/a/photo.heic\",\"missing\":true}]")),
          "a message as JSON has its attachments' metadata");
    check(checks,
          str_contains(json, S("\"reactions\":[{\"id\":12,\"type\":\"love\",\"emoji\":\"❤️\",\"sender\":\"+4700000001\","
                               "\"sender_name\":\"Ola\",\"is_from_me\":false,\"created_at\":\"2023-11-14T22:13:21.000Z\"}]")),
          "a message as JSON has its tapbacks");
    check(checks,
          str_ends_with(json, S("\"is_read\":true,\"date_read\":\"2023-11-14T22:13:22.000Z\","
                                "\"edited_at\":\"2023-11-14T22:13:23.000Z\"}\n")),
          "a received message as JSON has when it was read and edited");
    check(checks,
          str_equal(cli_format_message(arena, &received, &hiking, false, false),
                    S("2023-11-14T22:13:20.000Z [recv] Ola: [edited] Look\n  (1 attachment)\n")),
          "a received message as text shows the contact name, the edit and how many attachments");
    check(checks,
          str_ends_with(cli_format_message(arena, &received, &hiking, false, true),
                        S("\n  attachment: name=photo.heic mime=image/heic missing=true path=/a/photo.heic\n")),
          "with --attachments, each attachment's metadata is a line");

    Message unsent = { .id = 11, .text = S("gone"), .unsent_ms = 1, .sender = S("+4700000001"),
                       .attachments = &photo, .attachment_count = 1 };
    check(checks, str_ends_with(cli_format_message(arena, &unsent, &ola, false, false), S("[recv] +4700000001: [unsent]\n")),
          "an unsent message as text says so");
    check(checks, str_contains(cli_format_message(arena, &unsent, &ola, true, false), S("\"text\":\"\",")) &&
                      str_contains(cli_format_message(arena, &unsent, &ola, true, false), S("\"attachments\":[],")),
          "an unsent message as JSON has no text or attachments");

    Message added = { .from_me = true, .event = EVENT_MEMBER_ADDED, .member = S("+4700000001"), .member_name = S("Ola") };
    check(checks, str_ends_with(cli_format_message(arena, &added, &hiking, false, false), S(": added Ola to the group\n")),
          "a system message as text says what happened");
    check(checks,
          str_ends_with(cli_format_message(arena, &added, &hiking, true, false),
                        S("\"event\":\"member_added\",\"member\":\"+4700000001\",\"member_name\":\"Ola\"}\n")),
          "a system message as JSON has imcg's event fields");

    Message tapback = { .sender = S("+4700000001"), .reaction = S("👍"), .reaction_type = S("like"),
                        .text = S("Liked “New”"), .reacted_to_text = S("New"),
                        .reacted_to_guid = S("msg-5"), .sent_ms = 1700000000000 };
    check(checks,
          str_equal(cli_format_message(arena, &tapback, &ola, false, false),
                    S("2023-11-14T22:13:20.000Z [recv] +4700000001 added 👍 reaction to msg-5\n")),
          "a tapback as text is imsg's reaction line");
    check(checks,
          str_contains(cli_format_message(arena, &tapback, &ola, true, false),
                       S("\"text\":\"Liked “New”\"")) &&
              str_contains(cli_format_message(arena, &tapback, &ola, true, false),
                           S("\"is_reaction\":true,\"reaction_type\":\"like\",\"reaction_emoji\":\"👍\","
                             "\"is_reaction_add\":true,\"reacted_to_guid\":\"msg-5\"")),
          "a tapback as JSON has its own text and imsg's reaction fields");
    Message custom = { .reaction = S("🎉"), .reaction_type = S("custom"), .removed = true, .from_me = true };
    check(checks,
          str_contains(cli_format_message(arena, &custom, &ola, true, false),
                       S("\"reaction_type\":\"custom\",\"reaction_emoji\":\"🎉\",\"is_reaction_add\":false")),
          "a custom tapback taken back as JSON has its emoji");
}

int main(void)
{
    Arena *arena = arena_create(0);
    Checks checks = { 0 };
    // The view shows local times.
    check(&checks, env_set(S("TZ"), S("UTC"), nullptr) == ERR_OK, "the time zone is set");
    bodies_are_decoded(&checks, arena);
    bad_blobs_are_rejected(&checks, arena);
    chats_are_listed(&checks, arena);
    history_is_read(&checks, arena);
    unreadable_database_explains_itself(&checks, arena);
    new_messages_are_watched(&checks, arena);
    sending_passes_text_as_data(&checks, arena);
    watch_follows_one_chat(&checks, arena);
    messages_are_filtered(&checks, arena);
    command_lines_are_parsed(&checks);
    imsg_command_lines_are_parsed(&checks);
    contact_names_are_found(&checks, arena);
    contact_names_are_weighed(&checks, arena);
    tui_says_it_is_loading(&checks, arena);
    tui_is_drawn(&checks, arena);
    tui_moves_through_chats(&checks, arena);
    tui_takes_clicks(&checks, arena);
    tui_takes_a_message(&checks, arena);
    tui_reports_a_failed_send(&checks, arena);
    tui_follows_new_messages(&checks, arena);
    tui_links_urls_and_files(&checks, arena);
    thumbnails_are_upright_rgb(&checks, arena);
    videos_are_read_upright(&checks, arena);
    videos_play(&checks, arena);
    tui_shows_pictures(&checks, arena);
    tui_animates_pictures(&checks, arena);
    tui_shows_videos(&checks, arena);
    tui_plays_videos(&checks, arena);
    tui_text_is_fitted(&checks, arena);
    output_is_formatted(&checks, arena);
    arena_destroy(arena);
    printf("%zu checks, %zu failed\n", checks.run, checks.failed);
    return checks.failed == 0 ? 0 : 1;
}
