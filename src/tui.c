#include "tui.h"

#include <stdatomic.h>
#include <string.h>
#include <time.h>

#include "mc/platform/terminal.h"
#include "mc/term/ansi.h"
#include "mc/term/draw.h"
#include "mc/text/utf8.h"

enum {
    CHAT_LIMIT = 200,
    MESSAGE_LIMIT = 300,
    CHAT_COLUMN_MAX = 32,
    POLL_MS = 250,
    READ_BUFFER = 4096,
};

static const char SCREEN_SETUP[] = "\x1b[?1049h\x1b[?25l\x1b[2J\x1b[?2004h";
static const char SCREEN_RESTORE[] = "\x1b[?2004l\x1b[0m\x1b[?25h\x1b[?1049l";

static const Rgb TEXT = { 220, 220, 220 };
static const Rgb DIM = { 130, 130, 130 };
static const Rgb ACCENT = { 90, 160, 255 };
static const Rgb BACKGROUND = { 20, 20, 24 };
static const Rgb SELECTED = { 45, 55, 75 };

// ---- update ----

static void input_append(Tui *tui, String text)
{
    if (tui->input_len + text.len <= TUI_INPUT_CAPACITY) {
        memcpy(tui->input + tui->input_len, text.data, text.len);
        tui->input_len += text.len;
    }
}

static void input_delete_last(Tui *tui)
{
    while (tui->input_len > 0) {
        unsigned char byte = (unsigned char)tui->input[--tui->input_len];
        if ((byte & 0xC0) != 0x80) {
            return;
        }
    }
}

static TuiAction select_chat(Tui *tui, size_t index)
{
    if (index >= tui->chat_count || index == tui->selected) {
        return TUI_NONE;
    }
    tui->selected = index;
    tui->scroll = 0;
    return TUI_OPEN_CHAT;
}

TuiAction tui_handle(Tui *tui, Event event)
{
    if (event.key == KEY_ESCAPE || (event.ctrl && event.codepoint == 'c')) {
        return TUI_QUIT;
    }
    switch (event.key) {
    case KEY_UP:
        return tui->selected == 0 ? TUI_NONE : select_chat(tui, tui->selected - 1);
    case KEY_DOWN:
        return select_chat(tui, tui->selected + 1);
    case KEY_PAGE_UP:
        tui->scroll += 10;
        return TUI_NONE;
    case KEY_PAGE_DOWN:
        tui->scroll = tui->scroll > 10 ? tui->scroll - 10 : 0;
        return TUI_NONE;
    case KEY_BACKSPACE:
        input_delete_last(tui);
        return TUI_NONE;
    case KEY_ENTER:
        return tui->input_len > 0 && tui->chat_count > 0 ? TUI_SEND : TUI_NONE;
    case KEY_PASTE:
        input_append(tui, input_paste_text(event.raw));
        return TUI_NONE;
    case KEY_CHAR: {
        if (event.ctrl) {
            return TUI_NONE;
        }
        char bytes[UTF8_MAX_BYTES];
        input_append(tui, (String){ bytes, utf8_encode(event.codepoint, bytes) });
        return TUI_NONE;
    }
    default:
        return TUI_NONE;
    }
}

// ---- draw ----

static int chat_column_width(int width)
{
    int third = width / 3;
    return third < CHAT_COLUMN_MAX ? third : CHAT_COLUMN_MAX;
}

static void draw_chats(const Tui *tui, Screen *screen, Rect area, Arena *arena)
{
    size_t first = tui->selected >= (size_t)area.height ? tui->selected - (size_t)area.height + 1 : 0;
    for (int row = 0; row < area.height && first + (size_t)row < tui->chat_count; row++) {
        size_t i = first + (size_t)row;
        Rect line = { area.x, area.y + row, area.width, 1 };
        if (i == tui->selected) {
            screen_paint(screen, line, SELECTED);
        }
        screen_text(screen, area.x, line.y, 2, tui->unread[i] ? S("• ") : S("  "), ACCENT, ATTR_BOLD);
        screen_text(screen, area.x + 2, line.y, area.width - 2, cli_printable(arena, tui->chats[i].name), TEXT,
                    tui->unread[i] ? ATTR_BOLD : 0);
    }
}

// message_line is "HH:MM sender: body", the time dimmed and the sender bold,
// after a gutter holding a bold dot for a received message not yet read, and
// ending in a dimmed "read" when shows_read.
static String message_line(Arena *arena, const Message *message, bool shows_read)
{
    char time_text[8];
    time_t seconds = (time_t)(message->sent_ms / 1000);
    struct tm parts;
    localtime_r(&seconds, &parts);
    strftime(time_text, sizeof time_text, "%H:%M", &parts);
    Reaction sender = { .from_me = message->from_me, .sender = message->sender, .sender_name = message->sender_name };
    String who = cli_printable(arena, cli_person(&sender));
    String body = cli_printable(arena, cli_message_body(arena, message));
    bool unread = !message->from_me && !message->read && message->event == EVENT_NONE;
    return str_format(arena, "%s\x1b[2m%s\x1b[0m \x1b[1m%.*s\x1b[0m %.*s%s", unread ? "\x1b[1m•\x1b[0m " : "  ",
                      time_text, (int)who.len, who.data, (int)body.len, body.data,
                      shows_read ? " \x1b[2mread\x1b[0m" : "");
}

// last_sent is the index of the newest message from me, or message_count.
static size_t last_sent(const Tui *tui)
{
    for (size_t i = tui->message_count; i > 0; i--) {
        if (tui->messages[i - 1].from_me) {
            return i - 1;
        }
    }
    return tui->message_count;
}

// draw_messages lays the messages out from the bottom up, newest last, moved
// up by scroll rows. As in Messages, only the newest of mine says it was read.
static void draw_messages(const Tui *tui, Screen *screen, Rect area, Arena *arena)
{
    TextStyle style = { .fg = TEXT };
    int bottom = area.y + area.height + tui->scroll;
    size_t newest_mine = last_sent(tui);
    for (size_t i = tui->message_count; i > 0 && bottom > area.y; i--) {
        const Message *message = &tui->messages[i - 1];
        String line = message_line(arena, message, i - 1 == newest_mine && message->read);
        int rows = wrapped_rows(ansi_strip(arena, line), area.width);
        int top = bottom - rows;
        int skip = top < area.y ? area.y - top : 0;
        int visible_bottom = bottom < area.y + area.height ? bottom : area.y + area.height;
        if (visible_bottom > top + skip) {
            Rect rect = { area.x, top + skip, area.width, visible_bottom - top - skip };
            screen_wrapped(screen, rect, skip, line, style);
        }
        bottom = top;
    }
}

static void draw_input(const Tui *tui, Screen *screen, Rect line)
{
    String input = { tui->input, tui->input_len };
    int prompt = screen_text(screen, line.x, line.y, line.width, S("> "), ACCENT, ATTR_BOLD);
    int room = line.width - prompt - 1;
    size_t width = ansi_width(input);
    String shown = input;
    while (width > (size_t)room && shown.len > 0) {
        size_t position = 0;
        uint32_t codepoint;
        utf8_decode(shown, &position, &codepoint);
        shown = str_slice(shown, position, shown.len);
        width = ansi_width(shown);
    }
    int used = screen_text(screen, line.x + prompt, line.y, room, shown, TEXT, 0);
    screen_glyph(screen, line.x + prompt + used, line.y, 0x2588, ACCENT, 0);
}

void tui_draw(const Tui *tui, Screen *screen, Arena *arena)
{
    int width = screen_width(screen);
    int height = screen_height(screen);
    screen_paint(screen, (Rect){ 0, 0, width, height }, BACKGROUND);
    int left = chat_column_width(width);
    draw_chats(tui, screen, (Rect){ 0, 0, left, height }, arena);
    for (int y = 0; y < height; y++) {
        screen_glyph(screen, left, y, 0x2502, DIM, 0);
    }
    int x = left + 2;
    int right = width - x;
    if (tui->chat_count > 0) {
        screen_text(screen, x, 0, right, cli_printable(arena, tui->chats[tui->selected].name), ACCENT, ATTR_BOLD);
    }
    draw_text_right(screen, width, 0, tui->status, DIM, 0);
    draw_messages(tui, screen, (Rect){ x, 2, right, height - 4 }, arena);
    for (int column = x; column < width; column++) {
        screen_glyph(screen, column, height - 2, 0x2500, DIM, 0);
    }
    draw_input(tui, screen, (Rect){ x, height - 1, right, 1 });
}

// ---- run ----

// SendJob is one send on a worker thread; done is set, and the terminal woken,
// when it has finished.
typedef struct SendJob {
    Arena *arena;
    String guid;
    String text;
    Terminal *terminal;
    Thread thread;
    Error result;
    Err err;
    atomic_bool done;
} SendJob;

static void *run_send(void *argument)
{
    SendJob *job = argument;
    job->result = message_send_to_chat(job->arena, job->guid, CONTENT_TEXT, job->text, &job->err);
    atomic_store(&job->done, true);
    terminal_wake(job->terminal);
    return nullptr;
}

typedef struct View {
    Tui tui;
    ChatDb *db;
    const Contacts *contacts;
    Arena *chats_arena;
    Arena *messages_arena;
    Terminal *terminal;
    SendJob *job;
    char status[256];
} View;

[[nodiscard]] static Error load_messages(View *view, Err *err)
{
    Tui *tui = &view->tui;
    arena_reset(view->messages_arena);
    tui->messages = NULL;
    tui->message_count = 0;
    if (tui->chat_count == 0) {
        return ERR_OK;
    }
    const Chat *chat = &tui->chats[tui->selected];
    Error error = chatdb_history(view->db, view->messages_arena, chat->ids, chat->id_count, MESSAGE_LIMIT,
                                 &(MessageFilter){ 0 }, &tui->messages, &tui->message_count, err);
    for (size_t i = 0; i < tui->message_count; i++) {
        contacts_name_people(view->contacts, view->messages_arena, &tui->messages[i]);
    }
    return error;
}

// load_chats reloads the chat list, newest first, keeping the selected chat by
// id. A chat is marked unread when chat.db has unread messages in it, unless
// it was opened here since, or when newly_unread names it.
[[nodiscard]] static Error load_chats(View *view, const int64_t *newly_unread, size_t newly_count, Err *err)
{
    Tui *tui = &view->tui;
    Arena *arena = arena_create(0);
    Chat *chats;
    size_t count;
    Error error = contacts_chats(view->db, view->contacts, arena, CHAT_LIMIT, &chats, &count, err);
    if (error != ERR_OK) {
        arena_destroy(arena);
        return error;
    }
    int64_t selected_id = tui->chat_count > 0 ? tui->chats[tui->selected].id : 0;
    bool *unread = arena_push(arena, (count + 1) * sizeof *unread);
    size_t selected = 0;
    for (size_t i = 0; i < count; i++) {
        bool not_opened = true;
        for (size_t j = 0; j < tui->chat_count; j++) {
            if (tui->chats[j].id == chats[i].id) {
                not_opened = tui->unread[j];
            }
        }
        unread[i] = not_opened && chats[i].unread_count > 0;
        for (size_t j = 0; j < newly_count; j++) {
            unread[i] = unread[i] || chat_ids_contain(chats[i].ids, chats[i].id_count, newly_unread[j]);
        }
        if (chats[i].id == selected_id) {
            selected = i;
        }
    }
    if (view->chats_arena != NULL) {
        arena_destroy(view->chats_arena);
    }
    view->chats_arena = arena;
    tui->chats = chats;
    tui->unread = unread;
    tui->chat_count = count;
    tui->selected = selected;
    return ERR_OK;
}

static void set_status(View *view, const char *text)
{
    snprintf(view->status, sizeof view->status, "%s", text);
    view->tui.status = S(view->status);
}

static void start_send(View *view)
{
    Tui *tui = &view->tui;
    if (view->job != NULL) {
        set_status(view, "still sending…");
        return;
    }
    Arena *arena = arena_create(0);
    SendJob *job = arena_push(arena, sizeof *job);
    *job = (SendJob){
        .arena = arena,
        .guid = str_copy(arena, tui->chats[tui->selected].guid),
        .text = str_copy(arena, (String){ tui->input, tui->input_len }),
        .terminal = view->terminal,
    };
    if (thread_start(&job->thread, run_send, job, &job->err) != ERR_OK) {
        set_status(view, job->err.msg);
        arena_destroy(arena);
        return;
    }
    view->job = job;
    tui->input_len = 0;
    set_status(view, "sending…");
}

// finish_send collects a finished send and says how it went.
static void finish_send(View *view)
{
    SendJob *job = view->job;
    if (job == NULL || !atomic_load(&job->done)) {
        return;
    }
    thread_join(&job->thread);
    set_status(view, job->result == ERR_OK ? "sent" : job->err.msg);
    arena_destroy(job->arena);
    view->job = NULL;
}

// read_events reads what has arrived and applies each key, stopping early to
// quit, open a chat or send.
static TuiAction read_events(View *view)
{
    char bytes[READ_BUFFER];
    size_t len = 0;
    unsigned char byte;
    while (len < sizeof bytes && terminal_read_byte(view->terminal, len == 0 ? 0 : 5, &byte)) {
        bytes[len++] = (char)byte;
    }
    TuiAction last = TUI_NONE;
    size_t at = 0;
    while (at < len) {
        Event event;
        size_t used;
        input_decode((String){ bytes + at, len - at }, true, &event, &used);
        at += used == 0 ? 1 : used;
        TuiAction action = tui_handle(&view->tui, event);
        if (action == TUI_QUIT) {
            return TUI_QUIT;
        }
        if (action == TUI_SEND) {
            start_send(view);
        }
        if (action == TUI_OPEN_CHAT) {
            last = TUI_OPEN_CHAT;
        }
    }
    return last;
}

[[nodiscard]] static Error follow(View *view, MessageWatch *watch, Err *err)
{
    Arena *arena = arena_create(0);
    Message *messages;
    size_t count;
    Error error = message_watch_next(watch, arena, &messages, &count, err);
    if (error != ERR_OK || count == 0) {
        arena_destroy(arena);
        return error;
    }
    const Chat *open = view->tui.chat_count > 0 ? &view->tui.chats[view->tui.selected] : nullptr;
    int64_t *others = arena_push(arena, count * sizeof *others);
    size_t other_count = 0;
    for (size_t i = 0; i < count; i++) {
        bool in_open = open != nullptr && chat_ids_contain(open->ids, open->id_count, messages[i].chat_id);
        if (!in_open && !messages[i].from_me) {
            others[other_count++] = messages[i].chat_id;
        }
    }
    error = load_chats(view, others, other_count, err);
    if (error == ERR_OK) {
        error = load_messages(view, err);
    }
    arena_destroy(arena);
    return error;
}

[[nodiscard]] static Error run_view(View *view, Screen *screen, Err *err)
{
    MessageWatch watch;
    Error error = message_watch_open(view->db, nullptr, 0, (MessageFilter){ 0 }, 0, &watch, err);
    if (error != ERR_OK) {
        return error;
    }
    Arena *frame = arena_create(0);
    for (;;) {
        arena_reset(frame);
        tui_draw(&view->tui, screen, frame);
        StringBuilder out = str_builder_create(frame, 1 << 16);
        screen_render(screen, &out);
        error = terminal_write(view->terminal, str_builder_finish(&out), err);
        if (error != ERR_OK) {
            break;
        }
        TerminalReady ready = terminal_wait(view->terminal, POLL_MS);
        if (ready.resized) {
            TerminalSize size = terminal_size(view->terminal);
            screen_resize(screen, size.columns, size.rows);
        }
        if (ready.input) {
            TuiAction action = read_events(view);
            if (action == TUI_QUIT) {
                break;
            }
            if (action == TUI_OPEN_CHAT) {
                view->tui.unread[view->tui.selected] = false;
            }
            if (action == TUI_OPEN_CHAT && (error = load_messages(view, err)) != ERR_OK) {
                break;
            }
        }
        finish_send(view);
        if ((error = follow(view, &watch, err)) != ERR_OK) {
            break;
        }
    }
    arena_destroy(frame);
    return error;
}

Error tui_run(ChatDb *db, const Contacts *contacts, Err *err)
{
    View view = { .db = db, .contacts = contacts, .messages_arena = arena_create(0) };
    Error error = load_chats(&view, NULL, 0, err);
    if (error == ERR_OK) {
        error = load_messages(&view, err);
    }
    if (error == ERR_OK) {
        error = terminal_open(&view.terminal, err);
    }
    if (error == ERR_OK) {
        Screen *screen = screen_create(COLOR_DEPTH_TRUE);
        TerminalSize size = terminal_size(view.terminal);
        screen_resize(screen, size.columns, size.rows);
        error = terminal_write(view.terminal, S(SCREEN_SETUP), err);
        if (error == ERR_OK) {
            error = run_view(&view, screen, err);
        }
        (void)terminal_write(view.terminal, S(SCREEN_RESTORE), nullptr);
        screen_destroy(screen);
        if (view.job != NULL) {
            thread_join(&view.job->thread);
            arena_destroy(view.job->arena);
        }
        terminal_close(view.terminal);
    }
    if (view.chats_arena != NULL) {
        arena_destroy(view.chats_arena);
    }
    arena_destroy(view.messages_arena);
    return error;
}
