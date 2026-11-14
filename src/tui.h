#pragma once

#include "mc/term/input.h"
#include "mc/term/screen.h"

#include "chatdb/chatdb.h"
#include "chatdb/contacts.h"
#include "cli.h"
#include "send.h"
#include "watch_cmd.h"

enum { TUI_INPUT_CAPACITY = 4096 };

// Tui is what the full-screen view shows: the chats on the left, the open
// chat's messages on the right and the line being typed at the bottom.
// unread marks chats with messages you have not read; moving to one clears its
// mark, but not the chat shown at start, and only in memory, since imcg never
// writes chat.db.
typedef struct Tui {
    Chat *chats;
    bool *unread;
    size_t chat_count;
    size_t selected;
    Message *messages;
    size_t message_count;
    int scroll;
    char input[TUI_INPUT_CAPACITY];
    size_t input_len;
    String status;
} Tui;

// TuiAction is what the caller does after tui_handle: load the selected
// chat's messages, send the input to it, or stop.
typedef enum TuiAction { TUI_NONE, TUI_OPEN_CHAT, TUI_SEND, TUI_QUIT } TuiAction;

// tui_handle applies one key: up and down pick a chat, page up and down
// scroll its messages, typing edits the input, enter sends it, and escape or
// ctrl-c quits.
TuiAction tui_handle(Tui *tui, Event event);

// tui_draw paints the whole view on screen.
void tui_draw(const Tui *tui, Screen *screen, Arena *arena);

// tui_run shows the view on the terminal until the user quits, following new
// messages and sending on a worker thread so a slow osascript never freezes it.
[[nodiscard]] Error tui_run(ChatDb *db, const Contacts *contacts, Err *err);
