#pragma once

#include <stdint.h>

#include "chatdb/chatdb.h"
#include "send.h"

typedef enum Command { COMMAND_CHATS, COMMAND_HISTORY, COMMAND_WATCH, COMMAND_SEND, COMMAND_TUI } Command;

// Options is a parsed command line, taking imsg's flags. chat_id is 0 when
// watch follows every chat or send goes elsewhere; db is empty for the default
// chat.db; participants point into argv, from every --participants; start_ms and end_ms are 0 when not
// given; poll_ms is how often watch reads, from --debounce.
// CLI_MAX_PARTICIPANTS is how many --participants arguments are taken; each
// may also be a comma-separated list. Times are kept between CLI_MIN_YEAR and
// CLI_MAX_YEAR, where chat.db's nanosecond dates do not overflow.
enum { CLI_MAX_PARTICIPANTS = 64, CLI_MIN_YEAR = 1970, CLI_MAX_YEAR = 2200 };

typedef struct Options {
    Command command;
    int64_t chat_id;
    size_t limit;
    bool json;
    String db;
    bool no_contacts;
    bool unread_only;
    char *participants[CLI_MAX_PARTICIPANTS];
    size_t participant_count;
    int64_t start_ms;
    int64_t end_ms;
    bool attachments;
    bool reactions;
    int64_t since_rowid;
    int64_t poll_ms;
    String to;
    String chat_identifier;
    String chat_guid;
    String text;
    String file;
    Service service;
} Options;

static const char CLI_USAGE[] =
    "usage: imcg\n"
    "       imcg chats [--limit <n>] [--unread-only] [--json] [--db <path>] [--no-contacts]\n"
    "       imcg history (<chat-id> | --chat-id <id>) [--limit <n>] [--participants <handle>...]\n"
    "                    [--start <iso>] [--end <iso>] [--attachments] [--json] [--db <path>] [--no-contacts]\n"
    "       imcg watch [--chat-id <id>] [--since-rowid <id>] [--participants <handle>...] [--start <iso>]\n"
    "                  [--end <iso>] [--attachments] [--reactions] [--debounce <duration>] [--json] [--db <path>]\n"
    "                  [--no-contacts]\n"
    "       imcg send (<to> [<text>] | --to <to> | --chat-id <id> | --chat-identifier <id> | --chat-guid <guid>)\n"
    "                 [--text <text>] [--file <path>] [--service imessage|sms|auto] [--json] [--db <path>]\n";

// cli_parse reads argv into options; a malformed command line is
// ERR_INVALID_ARGUMENT. send takes one target and a text, a file or both. Its
// positional text is taken verbatim, so one starting with "-" is sent as
// written, unless it is one of send's flags.
[[nodiscard]] Error cli_parse(int argc, char **argv, Options *options, Err *err);

// cli_parse_time reads an RFC 3339 time, such as 2026-11-21T10:00:00Z or
// 2026-11-21T11:00:00.250+01:00, as Unix milliseconds.
bool cli_parse_time(String text, int64_t *unix_ms);

// cli_parse_duration reads a duration such as 250ms, 2s500ms, 1m or 1h; a bare
// number is seconds.
bool cli_parse_duration(String text, int64_t *ms);

// cli_printable shows the control characters in text instead of leaving them
// for the terminal to act on, since whoever messages you writes what chat.db
// holds: ESC as ^[ and DEL as ^?, as cat -v does, and a C1 control as U+FFFD.
// Newlines and tabs stay.
String cli_printable(Arena *arena, String text);

// cli_format_chat and cli_format_message give what imsg prints for a chat or
// message, ending in a newline: text with UTC times and control characters
// shown by cli_printable, or with json one JSON object leaving out strings
// that do not apply. A message's chat fields come from chat. The text form of
// a message shows its attachments' metadata when attachments, else how many
// it has.
String cli_format_chat(Arena *arena, const Chat *chat, bool json);
String cli_format_message(Arena *arena, const Message *message, const Chat *chat, bool json, bool attachments);
// cli_message_body is a message as the full-screen view shows it, with
// control characters shown by cli_printable: the text with its marks,
// attachments and tapbacks, or what a tapback did. URLs, and the names of
// attachments on disk, are OSC 8 hyperlinks; a link preview's file is left out.
String cli_message_body(Arena *arena, const Message *message);
// cli_person is "me", the contact name or the handle of whoever sent a tapback or message.
String cli_person(const Reaction *reaction);
