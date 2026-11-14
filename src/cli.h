#pragma once

#include <stdint.h>

#include "chatdb/chatdb.h"
#include "send.h"

typedef enum Command { COMMAND_CHATS, COMMAND_HISTORY, COMMAND_WATCH, COMMAND_SEND, COMMAND_TUI } Command;

// Options is a parsed command line. chat_id is 0 when watch follows every chat.
typedef struct Options {
    Command command;
    int64_t chat_id;
    size_t limit;
    bool json;
    String to;
    Content send_kind;
    String content;
} Options;

static const char CLI_USAGE[] = "usage: imcg\n"
                                "       imcg chats [--limit <n>] [--json]\n"
                                "       imcg history <chat-id> [--limit <n>] [--json]\n"
                                "       imcg watch [--chat-id <id>] [--json]\n"
                                "       imcg send <to> <text>\n"
                                "       imcg send <to> --file <path>\n";

// cli_parse reads argv into options; a malformed command line is
// ERR_INVALID_ARGUMENT. send takes its text verbatim, so a text starting with
// "-" is sent as written; only "--file <path>" in place of the text is a flag.
[[nodiscard]] Error cli_parse(int argc, char **argv, Options *options, Err *err);

// cli_format_chat and cli_format_message give one output line, ending in a
// newline: tab-separated with local times, or with json a JSON object with UTC
// times. The text form of a message starts with its chat id when with_chat.
String cli_format_chat(Arena *arena, const Chat *chat, bool json);
// The text form shows contact names, when filled in, instead of handles.
String cli_format_message(Arena *arena, const Message *message, bool json, bool with_chat);
// cli_message_body is the text form's last column: the text with its marks,
// attachments and tapbacks, or what a tapback did.
String cli_message_body(Arena *arena, const Message *message);
// cli_person is "me", the contact name or the handle of whoever sent a tapback or message.
String cli_person(const Reaction *reaction);
