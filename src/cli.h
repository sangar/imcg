#pragma once

#include <stdint.h>

#include "chatdb/chatdb.h"

typedef enum Command { COMMAND_CHATS, COMMAND_HISTORY, COMMAND_WATCH, COMMAND_SEND } Command;

// Options is a parsed command line. chat_id is 0 when watch follows every chat.
typedef struct Options {
    Command command;
    int64_t chat_id;
    size_t limit;
    bool json;
    String to;
    String text;
} Options;

static const char CLI_USAGE[] = "usage: imcg chats [--limit <n>] [--json]\n"
                                "       imcg history <chat-id> [--limit <n>] [--json]\n"
                                "       imcg watch [--chat-id <id>] [--json]\n"
                                "       imcg send <to> <text>\n";

// cli_parse reads argv into options; a malformed command line is
// ERR_INVALID_ARGUMENT. send takes its two arguments verbatim, so a text
// starting with "-" is sent as written.
[[nodiscard]] Error cli_parse(int argc, char **argv, Options *options, Err *err);

// cli_format_chat and cli_format_message give one output line, ending in a
// newline: tab-separated with local times, or with json a JSON object with UTC
// times. The text form of a message starts with its chat id when with_chat.
String cli_format_chat(Arena *arena, const Chat *chat, bool json);
// sender_name is the sender's contact name, empty when unknown; the text form
// shows it instead of the handle.
String cli_format_message(Arena *arena, const Message *message, String sender_name, bool json, bool with_chat);
