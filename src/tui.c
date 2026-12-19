#include "tui.h"

#include <assert.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <string.h>
#include <time.h>

#include "mc/platform/platform.h"
#include "mc/term/ansi.h"
#include "mc/text/unicode.h"
#include "tui/canvas.h"
#include "tui/element.h"
#include "tui/hints.h"
#include "tui/input.h"
#include "tui/list.h"
#include "tui/session.h"
#include "tui/text.h"

#include "cli.h"
#include "loader.h"
#include "pictures.h"
#include "send.h"

enum {
    MIN_WIDTH = 60,
    MIN_HEIGHT = 15,
    CHATS_WIDTH_MAX = 32,
    COMPOSER_ROWS_MAX = 5,
    LIST_MARGIN = 2,
    NAME_COLUMN = 3, // after the selection's marker and the unread mark
    DRAFT_BYTES = 4096,
    FILTER_BYTES = 128,
    MESSAGE_MARGIN = 1, // columns left free on each side of a message
    PICTURE_X = 3,      // the column pictures start in, under the time
    PICTURE_LINES = 8,  // the most lines a picture takes
    PICTURE_SCALE = 2,  // pixels a picture has for each of a cell's, for a Retina screen
    NOTICE_MS = 3000,
    SEND_CHECK_MS = 100,
    GLYPH_CURSOR = 0x2588, // █
};

// These are exactly the terminal's own colours at COLOR_DEPTH_16, the depth
// the view is drawn at, so the user's theme picks their shades.
static const Rgb BLACK = { 0, 0, 0 };
static const Rgb RED = { 205, 0, 0 };
static const Rgb CYAN = { 0, 205, 205 };
static const Rgb WHITE = { 229, 229, 229 };
static const Rgb BADGE = { 40, 40, 40 };

// ---- state ----

typedef struct View View;

// TextBox is text being edited: the message, or what a pane is searched for.
typedef struct TextBox {
    View *view;
    Element element;
    TuiText text;
    const char *prompt;
    bool multiline;
} TextBox;

// Label is text an element borrows, kept here until it is replaced.
typedef struct Label {
    Arena *arena;
    String text;
} Label;

typedef struct KeyHelp {
    const char *keys;
    const char *action;
} KeyHelp;

typedef struct Help {
    const KeyHelp *keys;
    size_t count;
} Help;

// SendJob is one send on a worker thread, which sets done when it has finished.
typedef struct SendJob {
    Arena *arena;
    String name;
    String guid;
    String text;
    Thread thread;
    Error result;
    Err err;
    atomic_bool done;
} SendJob;

typedef enum Ending { END_NONE, END_QUIT, END_INTERRUPTED } Ending;

// View is the full-screen view: the chats on the left, the open chat's
// messages on the right, the message being written below them, and a line of
// hints, notices or a search at the bottom. names are the chats' as shown.
// unread marks chats with messages you have not read; moving to one clears its
// mark, but not the chat shown at start, and only in memory, since imcg never
// writes chat.db. rows are the chats the filter keeps, and lines each message
// as styled text. Pictures show when the terminal said it shows them and how
// many pixels a cell has.
struct View {
    Arena *scratch;
    Tui *ui;
    Loader *loader;
    SendJob *job;
    Ending ending;

    Arena *chats_arena;
    Chat *chats;
    String *names;
    bool *unread;
    size_t chat_count;
    size_t *rows;
    size_t row_count;
    size_t open;

    Arena *messages_arena;
    Message *messages;
    String *lines;
    size_t message_count;
    int64_t shown_chat; // the one messages are from, or 0
    String messages_placeholder;
    Pictures *pictures;
    bool pictures_shown;
    TuiSize cell;

    Element chat_list;
    Element message_list;
    TextBox composer;
    TextBox chat_filter;
    TextBox message_search;
    Element hints;
    Element hinted; // the pane hints are for
    Element notice;
    Element help;
    Element discard;

    Label chats_info;
    Label messages_title;
    Label messages_info;
    Label composer_title;
    Label composer_info;
    Label notice_text;
    bool notice_is_error;
    int64_t notice_until_ms;
    Help help_shown;
};

// ---- text ----

// one_line is text as a label can show it: on one line, its control characters
// shown by cli_printable.
static String one_line(Arena *arena, String text)
{
    String line = str_replace_all(arena, cli_printable(arena, text), S("\n"), S(" "));
    return unicode_nfc(arena, str_replace_all(arena, line, S("\t"), S(" ")));
}

// fit cuts text to columns, ending in an ellipsis when it does not fit.
static String fit(Arena *arena, String text, int columns)
{
    if (unicode_width(text) <= (size_t)columns) {
        return text;
    }
    return str_concat(arena, ansi_truncate(text, (size_t)columns - 1), S("…"));
}

static void label_replace(Label *label, String text)
{
    arena_reset(label->arena);
    label->text = str_copy(label->arena, text);
}

// border_label puts text on the border of element with set, one of
// element_set_title and element_set_info, which would compare a new text with
// the old one they borrowed.
static void border_label(Label *label, Element element, void (*set)(Element element, String text, TuiColor color),
                         String text)
{
    if (!str_equal(label->text, text)) {
        set(element, (String){ 0 }, (TuiColor){ 0 });
        label_replace(label, text);
        set(element, label->text, (TuiColor){ 0 });
    }
}

[[gnu::format(printf, 3, 4)]] static void show_notice(View *view, bool is_error, const char *format, ...)
{
    ArenaMark mark = arena_mark(view->scratch);
    va_list args;
    va_start(args, format);
    label_replace(&view->notice_text, one_line(view->scratch, str_format_va(view->scratch, format, args)));
    va_end(args);
    view->notice_is_error = is_error;
    view->notice_until_ms = is_error ? INT64_MAX : tui_now_ms(view->ui) + NOTICE_MS;
    element_invalidate(view->notice, WORK_PAINT);
    arena_release(mark);
}

static void clear_notice(View *view)
{
    label_replace(&view->notice_text, (String){ 0 });
    view->notice_until_ms = INT64_MAX;
    element_invalidate(view->notice, WORK_PAINT);
}

static const Chat *open_chat(const View *view)
{
    return view->chat_count > 0 ? &view->chats[view->open] : nullptr;
}

static void focus(Element element)
{
    Error focused = element_focus(element, nullptr);
    assert(focused == ERR_OK);
}

static bool has_focus(const View *view, Element element)
{
    return element_equal(tui_focused(view->ui), element);
}

static bool is_shown(Element element)
{
    return !element_hidden(element);
}

static void present(Element element)
{
    Error presented = tui_present(element, nullptr);
    assert(presented == ERR_OK);
}

// ---- chats ----

// open_chat_at makes the chat at index the open one. Its messages follow from
// the loader, and until then the last ones stay, under their chat's name.
static void open_chat_at(View *view, size_t index)
{
    view->open = index;
    loader_open_chat(view->loader, &view->chats[index]);
}

static void mark_open_read(View *view)
{
    if (view->chat_count > 0) {
        view->unread[view->open] = false;
        element_invalidate(view->chat_list, WORK_PAINT);
    }
}

static void chat_moved(Element list, size_t row, void *state)
{
    View *view = state;
    open_chat_at(view, view->rows[row]);
    mark_open_read(view);
}

// filter_chats keeps the chats whose names hold the filter. The open chat
// stays selected, or the first one kept is opened instead.
static void filter_chats(View *view)
{
    ArenaMark mark = arena_mark(view->scratch);
    String wanted = unicode_lower(view->scratch, unicode_nfc(view->scratch, tui_text_string(&view->chat_filter.text)));
    size_t selected = SIZE_MAX;
    view->row_count = 0;
    for (size_t i = 0; i < view->chat_count; i++) {
        if (wanted.len == 0 || str_contains(unicode_lower(view->scratch, view->names[i]), wanted)) {
            selected = i == view->open ? view->row_count : selected;
            view->rows[view->row_count++] = i;
        }
    }
    arena_release(mark);
    tui_list_set_count(view->chat_list, view->row_count);
    element_invalidate(view->chat_list, WORK_PAINT);
    if (selected == SIZE_MAX && view->row_count > 0) {
        selected = 0;
        open_chat_at(view, view->rows[0]);
    }
    if (selected != SIZE_MAX) {
        tui_list_select(view->chat_list, selected);
    }
}

// is_same_chat is whether two lists' chats are one: the newest of merged
// chats, whose id the merged one has, can change.
static bool is_same_chat(const Chat *a, const Chat *b)
{
    return chat_ids_contain(a->ids, a->id_count, b->id) || chat_ids_contain(b->ids, b->id_count, a->id);
}

// is_unread is whether chat, listed anew, gets a mark: when chat.db has unread
// messages in it and it was not opened here, or when a message arrived in it
// while another chat was open.
static bool is_unread(const View *view, const Chat *chat, const Loaded *loaded)
{
    bool unread = chat->unread_count > 0;
    for (size_t i = 0; i < view->chat_count; i++) {
        unread = unread && (view->unread[i] || !is_same_chat(&view->chats[i], chat));
    }
    const Chat *open = open_chat(view);
    if (open != nullptr && is_same_chat(open, chat)) {
        return unread;
    }
    for (size_t i = 0; i < loaded->arrived_count; i++) {
        unread = unread || chat_ids_contain(chat->ids, chat->id_count, loaded->arrived[i]);
    }
    return unread;
}

static void show_chats(View *view, const Loaded *loaded)
{
    Arena *arena = loaded->arena;
    size_t count = loaded->chat_count;
    String *names = arena_push(arena, (count + 1) * sizeof *names);
    bool *unread = arena_push(arena, (count + 1) * sizeof *unread);
    size_t *rows = arena_push(arena, (count + 1) * sizeof *rows);
    const Chat *was_open = open_chat(view);
    size_t open = SIZE_MAX;
    for (size_t i = 0; i < count; i++) {
        names[i] = one_line(arena, loaded->chats[i].name);
        unread[i] = is_unread(view, &loaded->chats[i], loaded);
        open = was_open != nullptr && is_same_chat(was_open, &loaded->chats[i]) ? i : open;
    }
    arena_destroy(view->chats_arena);
    view->chats_arena = arena;
    view->chats = loaded->chats;
    view->names = names;
    view->unread = unread;
    view->chat_count = count;
    view->rows = rows;
    view->open = open == SIZE_MAX ? 0 : open;
    if (open == SIZE_MAX && count > 0) {
        open_chat_at(view, 0);
    }
    if (count == 0) {
        view->messages_placeholder = S("No messages yet");
    }
    filter_chats(view);
}

static void paint_chat(Canvas *canvas, size_t row, bool selected, const void *state)
{
    const View *view = state;
    size_t chat = view->rows[row];
    Screen *screen = canvas_screen(canvas);
    int width = canvas_size(canvas).width;
    bool barred = selected && has_focus(view, view->chat_list);
    uint8_t own = barred ? 0 : ATTR_DEFAULT_FG;
    uint8_t bold = selected || view->unread[chat] ? ATTR_BOLD : 0;
    if (barred) {
        screen_paint(screen, (Rect){ 0, 0, width, 1 }, WHITE);
    }
    if (selected) {
        canvas_text(canvas, 0, 0, S(">"), BLACK, own);
    }
    if (view->unread[chat]) {
        canvas_text(canvas, 1, 0, S("•"), barred ? BLACK : CYAN, ATTR_BOLD);
    }
    ArenaMark mark = arena_mark(view->scratch);
    String name = fit(view->scratch, view->names[chat], width - NAME_COLUMN);
    canvas_text(canvas, NAME_COLUMN, 0, name, BLACK, own | bold);
    arena_release(mark);
}

// paint_no_chats says why the list is empty.
static void paint_no_chats(Canvas *canvas, const void *state)
{
    const View *view = state;
    if (view->row_count > 0) {
        return;
    }
    ArenaMark mark = arena_mark(view->scratch);
    String filter = tui_text_string(&view->chat_filter.text);
    String reason = view->chats_arena == nullptr ? S("Loading chats…")
                    : view->chat_count == 0    ? S("No chats in Messages yet")
                                               : str_format(view->scratch, "No chats match “%.*s”. Esc clears the filter.",
                                                            (int)filter.len, filter.data);
    TuiSize size = canvas_size(canvas);
    screen_wrapped(canvas_screen(canvas), (Rect){ 1, 0, size.width - 2, size.height }, 0, reason,
                   (TextStyle){ .attrs = ATTR_DEFAULT_FG });
    arena_release(mark);
}

// ---- messages ----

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
    String who = one_line(arena, cli_person(&sender));
    String body = cli_message_body(arena, message);
    bool unread = !message->from_me && !message->read && message->event == EVENT_NONE;
    return str_format(arena, "%s\x1b[2m%s\x1b[0m \x1b[1m%.*s\x1b[0m %.*s%s", unread ? "\x1b[1;36m•\x1b[0m " : "  ",
                      time_text, (int)who.len, who.data, (int)body.len, body.data,
                      shows_read ? " \x1b[2mread\x1b[0m" : "");
}

// last_sent is the index of the newest message from me, or message_count.
static size_t last_sent(const View *view)
{
    for (size_t i = view->message_count; i > 0; i--) {
        if (view->messages[i - 1].from_me) {
            return i - 1;
        }
    }
    return view->message_count;
}

// write_lines puts each message's line in arena. As in Messages, only the
// newest of mine says it was read.
static void write_lines(View *view, Arena *arena)
{
    view->lines = arena_push(arena, (view->message_count + 1) * sizeof *view->lines);
    size_t newest_mine = last_sent(view);
    for (size_t i = 0; i < view->message_count; i++) {
        const Message *message = &view->messages[i];
        ArenaMark mark = arena_mark(view->scratch);
        view->lines[i] = str_copy(arena, message_line(view->scratch, message, i == newest_mine && message->read));
        arena_release(mark);
    }
}

// show_messages replaces the messages shown. A view at the newest message
// follows new ones, and one scrolled up in the same chat keeps its message at
// the bottom, or the oldest when that is gone.
static void show_messages(View *view, const Loaded *loaded)
{
    const Chat *open = open_chat(view);
    if (open == nullptr || !chat_ids_contain(open->ids, open->id_count, loaded->chat_id)) {
        arena_destroy(loaded->arena);
        return;
    }
    size_t bottom = tui_list_selected(view->message_list);
    bool holds = bottom + 1 < view->message_count && chat_ids_contain(open->ids, open->id_count, view->shown_chat);
    int64_t held_id = holds ? view->messages[bottom].id : 0;

    arena_destroy(view->messages_arena);
    view->messages_arena = loaded->arena;
    view->messages = loaded->messages;
    view->message_count = loaded->message_count;
    view->shown_chat = loaded->chat_id;
    write_lines(view, loaded->arena);

    size_t row = holds || view->message_count == 0 ? 0 : view->message_count - 1;
    for (size_t i = 0; holds && i < view->message_count; i++) {
        row = view->messages[i].id == held_id ? i : row;
    }
    view->messages_placeholder = S("No messages in this chat");
    tui_list_set_count(view->message_list, view->message_count);
    tui_list_select(view->message_list, row);
}

static bool is_video(const Attachment *attachment)
{
    return str_starts_with(attachment->mime_type, S("video/"));
}

// is_picture says whether attachment is shown as a picture: a video as its
// first frame.
static bool is_picture(const Attachment *attachment)
{
    return !attachment->missing && (str_starts_with(attachment->mime_type, S("image/")) || is_video(attachment));
}

// picture_side is the most pixels a picture is decoded at on its longer side.
static int picture_side(const View *view)
{
    return PICTURE_LINES * view->cell.height * PICTURE_SCALE;
}

// draw_play_badge draws a play button in the middle of picture, a video's
// first frame.
static void draw_play_badge(Screen *screen, Rect picture)
{
    String badge = S(" ▶ ");
    int width = (int)unicode_width(badge);
    if (picture.width < width) {
        return;
    }
    Rect at = { picture.x + (picture.width - width) / 2, picture.y + picture.height / 2, width, 1 };
    screen_paint(screen, at, BADGE);
    screen_text(screen, at.x, at.y, at.width, badge, WHITE, ATTR_BOLD);
}

// lay_pictures lays out the pictures of message from line y in a row width
// wide, draws them on canvas unless that is nullptr, and returns the lines
// they take: PICTURE_LINES for one still being decoded, and none for one that
// cannot be shown. A video's first frame has a play button over it until it
// plays. places, unless nullptr, gets where each attachment shows.
static int lay_pictures(const View *view, const Message *message, int width, Canvas *canvas, int y, Rect *places)
{
    if (view->pictures == nullptr || !view->pictures_shown || view->cell.width == 0 || view->cell.height == 0) {
        return 0;
    }
    int max_side = picture_side(view);
    TuiSize most = { width - PICTURE_X - MESSAGE_MARGIN, PICTURE_LINES };
    int64_t now_ms = tui_now_ms(view->ui);
    int lines = 0;
    for (size_t i = 0; i < message->attachment_count && most.width > 0; i++) {
        if (!is_picture(&message->attachments[i])) {
            continue;
        }
        String path = message->attachments[i].path;
        bool loading;
        int64_t next_ms;
        const TuiImage *image = pictures_find(view->pictures, path, max_side, now_ms, &next_ms, &loading);
        if (image == nullptr) {
            lines += loading ? PICTURE_LINES : 0;
            continue;
        }
        TuiSize cells = tui_image_cells(image->size, most, view->cell);
        Rect place = { PICTURE_X, y + lines, cells.width, cells.height };
        if (places != nullptr) {
            places[i] = place;
        }
        if (canvas != nullptr) {
            bool video = is_video(&message->attachments[i]);
            TuiImage shown = *image;
            shown.z = video ? -1 : 0;
            tui_image_draw(canvas_screen(canvas), place, shown);
            if (video && !pictures_playing(view->pictures, path)) {
                draw_play_badge(canvas_screen(canvas), place);
            }
            if (next_ms != INT64_MAX) {
                canvas_animate_at(canvas, next_ms);
            }
        }
        lines += cells.height;
    }
    return lines;
}

static int message_height(size_t row, int width, const void *state)
{
    const View *view = state;
    int text_width = width - 2 * MESSAGE_MARGIN;
    if (text_width < 1) {
        return 1;
    }
    return wrapped_rows(view->lines[row], text_width) +
           lay_pictures(view, &view->messages[row], width, nullptr, 0, nullptr);
}

// paint_message draws a message's line, its search marked, and its pictures under it.
static void paint_message(Canvas *canvas, size_t row, bool selected, const void *state)
{
    const View *view = state;
    TuiSize size = canvas_size(canvas);
    int text_width = size.width - 2 * MESSAGE_MARGIN;
    if (text_width < 1) {
        return;
    }
    String line = view->lines[row];
    canvas_wrapped(canvas, (Rect){ MESSAGE_MARGIN, 0, text_width, size.height }, 0, line,
                   tui_text_string(&view->message_search.text));
    lay_pictures(view, &view->messages[row], size.width, canvas, wrapped_rows(line, text_width), nullptr);
}

// message_clicked plays or stops a video clicked at x, y in a message.
static void message_clicked(Element list, size_t row, int x, int y, void *state)
{
    View *view = state;
    const Message *message = &view->messages[row];
    int width = element_frame(list).width - 2; // in the border, as the list lays out its rows
    int text_width = width - 2 * MESSAGE_MARGIN;
    if (message->attachment_count == 0 || text_width < 1) {
        return;
    }
    Rect *places = arena_push(view->scratch, message->attachment_count * sizeof *places);
    memset(places, 0, message->attachment_count * sizeof *places);
    lay_pictures(view, message, width, nullptr, wrapped_rows(view->lines[row], text_width), places);
    for (size_t i = 0; i < message->attachment_count; i++) {
        if (!rect_contains(places[i], x, y) || !is_video(&message->attachments[i])) {
            continue;
        }
        Err err;
        if (pictures_play(view->pictures, message->attachments[i].path, picture_side(view), &err) != ERR_OK) {
            show_notice(view, true, "%s", err.msg);
        }
        element_invalidate(list, WORK_PAINT);
    }
}

// paint_no_messages says why there are no messages.
static void paint_no_messages(Canvas *canvas, const void *state)
{
    const View *view = state;
    if (view->message_count > 0) {
        return;
    }
    TuiSize size = canvas_size(canvas);
    String text = view->messages_placeholder;
    int x = (size.width - (int)unicode_width(text)) / 2;
    canvas_text(canvas, x > 0 ? x : 0, size.height / 2, text, BLACK, ATTR_DEFAULT_FG | ATTR_ITALIC);
}

static void show_loaded(View *view, const Loaded *loaded)
{
    switch (loaded->kind) {
    case LOADED_CHATS:
        show_chats(view, loaded);
        break;
    case LOADED_MESSAGES:
        show_messages(view, loaded);
        break;
    case LOADED_FAILURE:
        show_notice(view, true, "%s", loaded->err.msg);
        arena_destroy(loaded->arena);
        break;
    }
}

// ---- sending ----

static void *run_send(void *argument)
{
    SendJob *job = argument;
    job->result = message_send_to_chat(job->arena, job->guid, CONTENT_TEXT, job->text, &job->err);
    atomic_store(&job->done, true);
    return nullptr;
}

static void start_send(View *view)
{
    const Chat *chat = open_chat(view);
    String text = tui_text_string(&view->composer.text);
    if (chat == nullptr || str_trim(text).len == 0) {
        return;
    }
    if (view->job != nullptr) {
        show_notice(view, true, "still sending the last message; send this one after it");
        return;
    }
    Arena *arena = arena_create(0);
    SendJob *job = arena_push(arena, sizeof *job);
    *job = (SendJob){
        .arena = arena,
        .name = str_copy(arena, view->names[view->open]),
        .guid = str_copy(arena, chat->guid),
        .text = str_copy(arena, text),
    };
    if (thread_start(&job->thread, run_send, job, &job->err) != ERR_OK) {
        show_notice(view, true, "%s", job->err.msg);
        arena_destroy(arena);
        return;
    }
    view->job = job;
    tui_text_clear(&view->composer.text);
    if (view->message_count > 0) {
        tui_list_select(view->message_list, view->message_count - 1);
    }
}

// finish_send says how a finished send went. The text of one that failed goes
// back to be sent again, unless another is being written.
static void finish_send(View *view)
{
    SendJob *job = view->job;
    if (job == nullptr || !atomic_load(&job->done)) {
        return;
    }
    thread_join(&job->thread);
    if (job->result == ERR_OK) {
        show_notice(view, false, "Sent to %.*s", (int)job->name.len, job->name.data);
    } else {
        show_notice(view, true, "not sent to %.*s: %s", (int)job->name.len, job->name.data, job->err.msg);
    }
    if (job->result != ERR_OK && view->composer.text.len == 0) {
        tui_text_set(&view->composer.text, job->text);
        element_invalidate(view->composer.element, WORK_PAINT);
    }
    arena_destroy(job->arena);
    view->job = nullptr;
}

// ---- text boxes ----

static bool is_char(const Event *event, uint32_t codepoint)
{
    return event->key == KEY_CHAR && !event->ctrl && !event->alt && event->codepoint == codepoint;
}

static bool is_ctrl(const Event *event, uint32_t codepoint)
{
    return event->key == KEY_CHAR && event->ctrl && event->codepoint == codepoint;
}

// text_columns is how wide the text of a box width columns wide wraps, with
// room for the cursor after a full row.
static int text_columns(const TextBox *box, int width)
{
    return width - (int)unicode_width(S(box->prompt)) - 1;
}

// paint_text_box draws the rows around the cursor, which is a block after the
// text or an underline on a character, so that it shows without colour.
static void paint_text_box(Canvas *canvas, const void *state)
{
    const TextBox *box = state;
    Arena *scratch = box->view->scratch;
    ArenaMark mark = arena_mark(scratch);
    TuiSize size = canvas_size(canvas);
    int x = canvas_text(canvas, 0, 0, S(box->prompt), BLACK, ATTR_DEFAULT_FG | ATTR_BOLD);
    String text = tui_text_string(&box->text);
    TuiTextLayout layout = tui_text_layout(scratch, text, box->text.cursor, text_columns(box, size.width));
    size_t height = (size_t)size.height;
    size_t first = layout.cursor_row >= height ? layout.cursor_row - height + 1 : 0;
    for (size_t i = first; i < layout.count && i < first + height; i++) {
        canvas_text(canvas, x, (int)(i - first), str_slice(text, layout.rows[i].start, layout.rows[i].end), BLACK,
                    ATTR_DEFAULT_FG);
    }
    Cell *cursor = screen_cell(canvas_screen(canvas), x + layout.cursor_column, (int)(layout.cursor_row - first));
    if (has_focus(box->view, box->element) && cursor != nullptr) {
        if (cursor->glyph == ' ') {
            canvas_glyph(canvas, x + layout.cursor_column, (int)(layout.cursor_row - first), GLYPH_CURSOR, BLACK,
                         ATTR_DEFAULT_FG);
        } else {
            cursor->attrs |= ATTR_UNDERLINE;
        }
    }
    arena_release(mark);
}

static TuiTextEdit edit_text(TextBox *box, const Event *event)
{
    TuiText *text = &box->text;
    if (event->key == KEY_PASTE) {
        return tui_text_paste(text, input_paste_text(event->raw), box->multiline) ? TUI_TEXT_TAKEN : TUI_TEXT_FULL;
    }
    if (is_ctrl(event, 'u')) {
        tui_text_delete(text, tui_text_line_start(tui_text_string(text), text->cursor), text->cursor);
        return TUI_TEXT_TAKEN;
    }
    return tui_text_key(text, event);
}

// edit applies a key that edits box and returns whether it was one.
static bool edit(TextBox *box, const Event *event)
{
    TuiTextEdit edited = edit_text(box, event);
    if (edited == TUI_TEXT_FULL) {
        show_notice(box->view, true, "no room for that: the text can be %zu bytes", box->text.capacity);
    }
    element_invalidate(box->element, WORK_PAINT);
    return edited != TUI_TEXT_IGNORED;
}

static bool composer_event(Element self, const Event *event, void *state)
{
    TextBox *box = state;
    View *view = box->view;
    if (event->key == KEY_ENTER) {
        start_send(view);
        return true;
    }
    if (event->key == KEY_ESCAPE) {
        focus(view->chat_list);
        return true;
    }
    if (event->key == KEY_UP || event->key == KEY_DOWN) {
        element_invalidate(self, WORK_PAINT);
        return tui_text_move_row(&box->text, view->scratch, text_columns(box, element_bounds(self).width - 2),
                                 event->key == KEY_UP ? -1 : 1);
    }
    return edit(box, event);
}

// ---- searching ----

static void open_search(TextBox *box)
{
    element_set_hidden(box->element, false);
    focus(box->element);
}

static void close_search(TextBox *box, Element pane)
{
    focus(pane);
    element_set_hidden(box->element, true);
}

static void clear_chat_filter(View *view)
{
    tui_text_clear(&view->chat_filter.text);
    filter_chats(view);
}

static void mark_matches(View *view)
{
    element_invalidate(view->message_list, WORK_PAINT);
}

static void clear_message_search(View *view)
{
    tui_text_clear(&view->message_search.text);
    mark_matches(view);
}

// find_message scrolls to the next message that holds the search, ignoring
// case and styles: older or newer than the one at the bottom, or that one with
// here_too.
static void find_message(View *view, bool older, bool here_too)
{
    String search = tui_text_string(&view->message_search.text);
    if (search.len == 0 || view->message_count == 0) {
        return;
    }
    size_t at = tui_list_selected(view->message_list);
    ArenaMark mark = arena_mark(view->scratch);
    String wanted = unicode_lower(view->scratch, search);
    size_t found = SIZE_MAX;
    for (size_t step = here_too ? 0 : 1; found == SIZE_MAX && (older ? step <= at : at + step < view->message_count);
         step++) {
        size_t i = older ? at - step : at + step;
        found = str_contains(unicode_lower(view->scratch, ansi_strip(view->scratch, view->lines[i])), wanted) ? i : found;
    }
    arena_release(mark);
    if (found == SIZE_MAX) {
        show_notice(view, false, older ? "No older match" : "No newer match");
        return;
    }
    tui_list_select(view->message_list, found);
}

// is_done is whether event leaves a search with what it found: Enter, or a Tab.
static bool is_done(const Event *event)
{
    return event->key == KEY_ENTER || event->key == KEY_TAB || event->key == KEY_BACKTAB;
}

static bool chat_filter_event(Element self, const Event *event, void *state)
{
    TextBox *box = state;
    View *view = box->view;
    if (event->key == KEY_ESCAPE) {
        clear_chat_filter(view);
    }
    if (event->key == KEY_ESCAPE || is_done(event)) {
        close_search(box, view->chat_list);
        return true;
    }
    if (event->key == KEY_UP || event->key == KEY_DOWN) {
        return tui_list_move(view->chat_list, event->key == KEY_UP ? TUI_LIST_UP : TUI_LIST_DOWN);
    }
    size_t before = box->text.len;
    bool taken = edit(box, event);
    if (box->text.len != before) {
        filter_chats(view);
    }
    return taken;
}

static bool message_search_event(Element self, const Event *event, void *state)
{
    TextBox *box = state;
    View *view = box->view;
    if (event->key == KEY_ESCAPE) {
        clear_message_search(view);
    }
    if (event->key == KEY_ESCAPE || is_done(event)) {
        close_search(box, view->message_list);
        find_message(view, true, true);
        return true;
    }
    bool taken = edit(box, event);
    mark_matches(view);
    return taken;
}

// ---- keys ----

static const KeyHelp CHATS_HELP[] = {
    { "↑ ↓  j k", "Move to a chat and open it" },
    { "g G  Home End", "First, last chat" },
    { "PgUp PgDn", "Page; Ctrl-U Ctrl-D half a page" },
    { "Enter", "Write a message" },
    { "/", "Filter by name; Esc clears it" },
    { "Tab Shift-Tab", "Next, previous pane" },
    { "Ctrl-Z", "Suspend" },
    { "q  Ctrl-C", "Quit" },
};

static const KeyHelp MESSAGES_HELP[] = {
    { "↑ ↓  j k", "Scroll a line" },
    { "g G  Home End", "Oldest, newest message" },
    { "PgUp PgDn", "Page; Ctrl-U Ctrl-D half a page" },
    { "Enter", "Write a message" },
    { "/", "Search; Esc clears it" },
    { "n N", "Next older, newer match" },
    { "Esc  Tab", "Back to the chats, next pane" },
    { "Ctrl-Z", "Suspend" },
    { "q  Ctrl-C", "Quit" },
};

enum { HELP_KEYS_WIDTH = 16, HELP_WIDTH = 50 };

static TuiSize measure_help(const void *state)
{
    const View *view = state;
    return (TuiSize){ HELP_WIDTH, (int)view->help_shown.count };
}

static void paint_help(Canvas *canvas, const void *state)
{
    const View *view = state;
    for (size_t i = 0; i < view->help_shown.count; i++) {
        canvas_text(canvas, 1, (int)i, S(view->help_shown.keys[i].keys), BLACK, ATTR_DEFAULT_FG | ATTR_BOLD);
        canvas_text(canvas, 1 + HELP_KEYS_WIDTH, (int)i, S(view->help_shown.keys[i].action), BLACK, ATTR_DEFAULT_FG);
    }
}

static bool help_event(Element self, const Event *event, void *state)
{
    bool closes = event->key == KEY_ESCAPE || event->key == KEY_ENTER || is_char(event, 'q') || is_char(event, '?');
    if (closes) {
        tui_dismiss(self.owner);
    }
    return closes;
}

static const char DISCARD_QUESTION[] = "Quit and discard the message you wrote? [y/N]";

static TuiSize measure_discard(const void *state)
{
    return (TuiSize){ (int)sizeof DISCARD_QUESTION + 1, 1 };
}

static void paint_discard(Canvas *canvas, const void *state)
{
    canvas_text(canvas, 1, 0, S(DISCARD_QUESTION), BLACK, ATTR_DEFAULT_FG);
}

static bool discard_event(Element self, const Event *event, void *state)
{
    View *view = state;
    if (is_char(event, 'y') || is_char(event, 'Y')) {
        view->ending = END_QUIT;
        return true;
    }
    if (event->key == KEY_ESCAPE || event->key == KEY_ENTER || is_char(event, 'n') || is_char(event, 'N') ||
        is_char(event, 'q')) {
        tui_dismiss(self.owner);
        return true;
    }
    return false;
}

// half_page moves the focused pane by half its height.
static bool half_page(View *view, int direction)
{
    int half = element_bounds(has_focus(view, view->chat_list) ? view->chat_list : view->message_list).height / 2;
    if (has_focus(view, view->message_list)) {
        for (int i = 0; i < half; i++) {
            tui_list_move(view->message_list, direction < 0 ? TUI_LIST_UP : TUI_LIST_DOWN);
        }
        return true;
    }
    if (!has_focus(view, view->chat_list) || view->row_count == 0) {
        return false;
    }
    size_t selected = tui_list_selected(view->chat_list);
    size_t last = view->row_count - 1;
    size_t row = direction < 0 ? (selected > (size_t)half ? selected - (size_t)half : 0)
                               : (last - selected > (size_t)half ? selected + (size_t)half : last);
    tui_list_select(view->chat_list, row);
    chat_moved(view->chat_list, row, view);
    return true;
}

static bool quit(View *view)
{
    if (view->composer.text.len > 0) {
        present(view->discard);
    } else {
        view->ending = END_QUIT;
    }
    return true;
}

static bool escape(View *view, bool in_messages)
{
    if (in_messages && view->message_search.text.len > 0) {
        clear_message_search(view);
    } else if (in_messages) {
        focus(view->chat_list);
    } else {
        clear_chat_filter(view);
    }
    return true;
}

// workspace_event takes the keys the focused pane left.
static bool workspace_event(Element self, const Event *event, void *state)
{
    View *view = state;
    bool in_messages = has_focus(view, view->message_list);
    bool in_chats = has_focus(view, view->chat_list);
    if (event->key == KEY_PAGE_UP || event->key == KEY_PAGE_DOWN) {
        return tui_list_move(view->message_list, event->key == KEY_PAGE_UP ? TUI_LIST_PAGE_UP : TUI_LIST_PAGE_DOWN);
    }
    if (!in_messages && !in_chats) {
        return false;
    }
    if (is_ctrl(event, 'u') || is_ctrl(event, 'd')) {
        return half_page(view, is_ctrl(event, 'u') ? -1 : 1);
    }
    if (event->key == KEY_ESCAPE) {
        return escape(view, in_messages);
    }
    if (event->key == KEY_ENTER) {
        mark_open_read(view);
        focus(view->composer.element);
        return true;
    }
    if (is_char(event, '/')) {
        open_search(in_messages ? &view->message_search : &view->chat_filter);
        return true;
    }
    if (is_char(event, '?')) {
        view->help_shown = in_messages ? (Help){ MESSAGES_HELP, countof(MESSAGES_HELP) }
                                       : (Help){ CHATS_HELP, countof(CHATS_HELP) };
        element_invalidate(view->help, WORK_LAYOUT);
        present(view->help);
        return true;
    }
    if (is_char(event, 'q')) {
        return quit(view);
    }
    if (in_messages && (is_char(event, 'n') || is_char(event, 'N'))) {
        find_message(view, is_char(event, 'n'), false);
        return true;
    }
    return false;
}

// view_handle applies one event and returns whether it was taken. An error
// stays until a key is pressed.
static bool view_handle(View *view, const Event *event)
{
    if (view->notice_is_error && event->key != KEY_UNKNOWN) {
        clear_notice(view);
    }
    if (is_ctrl(event, 'c')) {
        view->ending = END_INTERRUPTED;
        return true;
    }
    return tui_dispatch(view->ui, view->scratch, event);
}

// ---- drawing ----

static void paint_notice(Canvas *canvas, const void *state)
{
    const View *view = state;
    ArenaMark mark = arena_mark(view->scratch);
    int x = view->notice_is_error ? canvas_text(canvas, 0, 0, S("error: "), RED, ATTR_BOLD) : 0;
    canvas_text(canvas, x, 0, fit(view->scratch, view->notice_text.text, canvas_size(canvas).width - x), BLACK,
                ATTR_DEFAULT_FG);
    arena_release(mark);
}

static void place_panes(View *view, int width, int height)
{
    int left = width / 3 < CHATS_WIDTH_MAX ? width / 3 : CHATS_WIDTH_MAX;
    int right = width - left;
    int body = height - 1;
    const TextBox *box = &view->composer;
    ArenaMark mark = arena_mark(view->scratch);
    size_t rows = tui_text_layout(view->scratch, tui_text_string(&box->text), box->text.cursor,
                                  text_columns(box, right - 2)).count;
    arena_release(mark);
    int composer = 2 + (rows < COMPOSER_ROWS_MAX ? (int)rows : COMPOSER_ROWS_MAX);
    element_set_frame(view->chat_list, (Rect){ 0, 0, left, body });
    element_set_frame(view->message_list, (Rect){ left, 0, right, body - composer });
    element_set_frame(box->element, (Rect){ left, body - composer, right, composer });
    Element footer[] = { view->hints, view->notice, view->chat_filter.element, view->message_search.element };
    for (size_t i = 0; i < countof(footer); i++) {
        element_set_frame(footer[i], (Rect){ 1, body, width - 2, 1 });
    }
}

// label_panes puts on the borders whose messages show, whom a message goes to,
// and where in the chats and messages the panes are.
static void label_panes(View *view)
{
    ArenaMark mark = arena_mark(view->scratch);
    Arena *scratch = view->scratch;
    String chats_info = S("");
    if (view->row_count > 0) {
        chats_info = str_format(scratch, "%zu/%zu", tui_list_selected(view->chat_list) + 1, view->row_count);
    }
    String messages_info = S("");
    if (view->message_count > 0) {
        messages_info = str_format(scratch, "%zu/%zu", tui_list_selected(view->message_list) + 1, view->message_count);
    }
    String title = S("Messages");
    for (size_t i = 0; i < view->chat_count; i++) {
        if (chat_ids_contain(view->chats[i].ids, view->chats[i].id_count, view->shown_chat)) {
            title = view->names[i];
        }
    }
    String recipient = S("Message");
    if (view->chat_count > 0) {
        recipient = str_concat(scratch, S("To "), view->names[view->open]);
    }
    int room = element_frame(view->message_list).width - 20;
    border_label(&view->chats_info, view->chat_list, element_set_info, chats_info);
    border_label(&view->messages_info, view->message_list, element_set_info, messages_info);
    border_label(&view->messages_title, view->message_list, element_set_title, fit(scratch, title, room));
    border_label(&view->composer_title, view->composer.element, element_set_title, fit(scratch, recipient, room));
    border_label(&view->composer_info, view->composer.element, element_set_info,
                 view->job != nullptr ? S("sending…") : S(""));
    arena_release(mark);
}

static void arrange_footer(View *view)
{
    static const TuiHint CHATS_HINTS[] = {
        { { "↑↓", 6 }, { "move", 4 } },  { { "enter", 5 }, { "write", 5 } }, { { "tab", 3 }, { "pane", 4 } },
        { { "/", 1 }, { "filter", 6 } }, { { "q", 1 }, { "quit", 4 } },      { { "?", 1 }, { "help", 4 } },
    };
    static const TuiHint MESSAGES_HINTS[] = {
        { { "↑↓", 6 }, { "scroll", 6 } }, { { "enter", 5 }, { "write", 5 } }, { { "tab", 3 }, { "pane", 4 } },
        { { "/", 1 }, { "search", 6 } },  { { "q", 1 }, { "quit", 4 } },      { { "?", 1 }, { "help", 4 } },
    };
    static const TuiHint COMPOSER_HINTS[] = {
        { { "enter", 5 }, { "send", 4 } },       { { "esc", 3 }, { "chats", 5 } }, { { "tab", 3 }, { "pane", 4 } },
        { { "pgup", 4 }, { "scroll", 6 } },      { { "ctrl-c", 6 }, { "quit", 4 } },
    };
    Element focused = tui_focused(view->ui);
    if (!element_equal(focused, view->hinted)) {
        view->hinted = focused;
        if (element_equal(focused, view->chat_list)) {
            tui_hints_set(view->hints, CHATS_HINTS, countof(CHATS_HINTS));
        } else if (element_equal(focused, view->message_list)) {
            tui_hints_set(view->hints, MESSAGES_HINTS, countof(MESSAGES_HINTS));
        } else if (element_equal(focused, view->composer.element)) {
            tui_hints_set(view->hints, COMPOSER_HINTS, countof(COMPOSER_HINTS));
        }
    }
    bool searching = is_shown(view->chat_filter.element) || is_shown(view->message_search.element);
    bool noticing = view->notice_text.text.len > 0;
    element_set_hidden(view->notice, searching || !noticing);
    element_set_hidden(view->hints, searching || noticing);
}

static void draw_too_small(Screen *screen, int width, int height)
{
    char text[64];
    snprintf(text, sizeof text, "Terminal too small: need %d×%d, have %d×%d", MIN_WIDTH, MIN_HEIGHT, width, height);
    screen_paint_default(screen, (Rect){ 0, 0, width, height }, BLACK);
    screen_wrapped(screen, (Rect){ 0, 0, width, height }, 0, S(text), (TextStyle){ .attrs = ATTR_DEFAULT_FG });
}

// view_draw brings screen up to date.
static void view_draw(Screen *screen, void *context)
{
    View *view = context;
    int width = screen_width(screen);
    int height = screen_height(screen);
    if (width < MIN_WIDTH || height < MIN_HEIGHT) {
        draw_too_small(screen, width, height);
        element_invalidate(tui_root(view->ui), WORK_PAINT);
        return;
    }
    place_panes(view, width, height);
    arrange_footer(view);
    label_panes(view);
    tui_frame(view->ui, view->scratch, screen);
    if (view->pictures != nullptr) {
        pictures_tidy(view->pictures, screen);
    }
}

// ---- the tree ----

static void add(Element parent, Element child)
{
    Error added = element_add(parent, child, nullptr);
    assert(added == ERR_OK);
}

static Element attach(Element parent, ElementSpec spec)
{
    Element element = element_create(parent.owner, spec);
    add(parent, element);
    return element;
}

static void add_text_box(View *view, Arena *arena, Element parent, TextBox *box, ElementSpec spec, size_t capacity)
{
    box->view = view;
    box->text = (TuiText){ .bytes = arena_push(arena, capacity), .capacity = capacity };
    memset(box->text.bytes, 0, capacity);
    spec.focusable = true;
    spec.ops.paint = paint_text_box;
    spec.state = box;
    box->element = attach(parent, spec);
}

static Element add_dialog(View *view, const char *title, ElementOps ops)
{
    return attach(tui_root(view->ui),
                  (ElementSpec){ .position = TUI_ABSOLUTE, .align_x = ALIGN_CENTER, .align_y = ALIGN_CENTER,
                                 .width = tui_fit(), .height = tui_fit(), .border = BORDER_NORMAL, .title = S(title),
                                 .opaque = true, .focusable = true, .hidden = true, .ops = ops, .state = view });
}

// view_create makes the view in arena, without a loader. It is drawn in the
// terminal's own colours, or in none at COLOR_DEPTH_NONE.
static View *view_create(Arena *arena, ColorDepth depth)
{
    View *view = arena_push(arena, sizeof *view);
    *view = (View){
        .scratch = arena_create(0),
        .ui = tui_create(arena, depth == COLOR_DEPTH_NONE ? COLOR_DEPTH_NONE : COLOR_DEPTH_16),
        .messages_placeholder = S("Loading messages…"),
        .composer = { .prompt = " ", .multiline = true },
        .chat_filter = { .prompt = "Filter chats: " },
        .message_search = { .prompt = "Search messages: " },
        .notice_until_ms = INT64_MAX,
    };
    Label *labels[] = { &view->chats_info, &view->messages_title, &view->messages_info, &view->composer_title,
                        &view->composer_info, &view->notice_text };
    for (size_t i = 0; i < countof(labels); i++) {
        labels[i]->arena = arena_create(0);
    }
    Element workspace = attach(tui_root(view->ui), (ElementSpec){ .ops = { .event = workspace_event }, .state = view });
    view->chat_list = tui_list_create(view->ui, (ElementSpec){ .border = BORDER_NORMAL, .title = S("Chats") },
                                      (TuiListSpec){ .paint_row = paint_chat, .changed = chat_moved, .state = view,
                                                     .margin = LIST_MARGIN, .plain = true });
    add(workspace, view->chat_list);
    attach(view->chat_list, (ElementSpec){ .position = TUI_ABSOLUTE, .pass_through = true,
                                           .ops = { .paint = paint_no_chats }, .state = view });
    view->message_list =
        tui_list_create(view->ui, (ElementSpec){ .border = BORDER_NORMAL },
                        (TuiListSpec){ .paint_row = paint_message, .height = message_height, .click = message_clicked,
                                       .state = view, .from_bottom = true, .scroll = true });
    add(workspace, view->message_list);
    attach(view->message_list, (ElementSpec){ .position = TUI_ABSOLUTE, .pass_through = true,
                                              .ops = { .paint = paint_no_messages }, .state = view });
    add_text_box(view, arena, workspace, &view->composer,
                 (ElementSpec){ .border = BORDER_NORMAL, .ops = { .event = composer_event } }, DRAFT_BYTES);
    add_text_box(view, arena, workspace, &view->chat_filter,
                 (ElementSpec){ .hidden = true, .ops = { .event = chat_filter_event } }, FILTER_BYTES);
    add_text_box(view, arena, workspace, &view->message_search,
                 (ElementSpec){ .hidden = true, .ops = { .event = message_search_event } }, FILTER_BYTES);
    view->hints = tui_hints_create(view->ui, (ElementSpec){ 0 }, nullptr, 0);
    add(workspace, view->hints);
    view->notice = attach(workspace, (ElementSpec){ .hidden = true, .ops = { .paint = paint_notice }, .state = view });
    view->help = add_dialog(view, "Help", (ElementOps){ measure_help, paint_help, help_event });
    view->discard = add_dialog(view, "Quit", (ElementOps){ measure_discard, paint_discard, discard_event });
    return view;
}

static void view_destroy(View *view)
{
    Arena *arenas[] = { view->chats_info.arena,     view->messages_title.arena, view->messages_info.arena,
                        view->composer_title.arena, view->composer_info.arena,  view->notice_text.arena,
                        view->chats_arena,          view->messages_arena,       view->scratch };
    for (size_t i = 0; i < countof(arenas); i++) {
        arena_destroy(arenas[i]);
    }
}

// ---- run ----

static bool take_event(TuiSession *session, const Event *event, void *context)
{
    View *view = context;
    bool taken = view_handle(view, event);
    if (view->ending != END_NONE) {
        tui_session_quit(session);
    }
    return taken;
}

// tick takes what the threads have for the view. The loader wakes the session,
// but a send can outlive it, so that is looked at now and then.
[[nodiscard]] static Error tick(TuiSession *session, void *context, Err *err)
{
    View *view = context;
    const Loaded *loaded;
    while ((loaded = loader_take(view->loader, 0)) != nullptr) {
        show_loaded(view, loaded);
    }
    finish_send(view);
    if (view->pictures != nullptr && pictures_take(view->pictures)) {
        element_invalidate(view->message_list, WORK_PAINT);
    }
    view->cell = tui_session_cell(session);
    if (tui_now_ms(view->ui) >= view->notice_until_ms) {
        clear_notice(view);
    }
    if (view->notice_until_ms != INT64_MAX) {
        tui_session_wake_at(session, view->notice_until_ms);
    }
    if (view->job != nullptr) {
        tui_session_wake_at(session, tui_now_ms(view->ui) + SEND_CHECK_MS);
    }
    return ERR_OK;
}

static void wake(void *context)
{
    tui_session_wake(context);
}

static void pictures_answered(TuiSession *session, bool shown, void *context)
{
    View *view = context;
    view->pictures_shown = shown;
    view->cell = tui_session_cell(session);
    element_invalidate(view->message_list, WORK_PAINT);
}

// wait_for_send waits for a send the view was left during, once the terminal
// is back, where a Ctrl-C gives it up.
[[nodiscard]] static Error wait_for_send(View *view, Err *err)
{
    SendJob *job = view->job;
    if (job == nullptr) {
        return ERR_OK;
    }
    fprintf(stderr, "imcg: finishing the message to %.*s\n", (int)job->name.len, job->name.data);
    thread_join(&job->thread);
    Error result = job->result;
    if (result != ERR_OK) {
        result = err_set(err, result, "not sent to %.*s: %s", (int)job->name.len, job->name.data, job->err.msg);
    }
    arena_destroy(job->arena);
    return result;
}

Error run_tui(ChatDb *db, const Contacts *contacts, bool *interrupted, Err *err)
{
    Arena *arena = arena_create(0);
    TuiSession *session;
    Error error = tui_session_open(arena, (TuiSessionModes){ .mouse = true, .paste = true }, &session, err);
    if (error != ERR_OK) {
        arena_destroy(arena);
        return error;
    }
    View *view = view_create(arena, tui_session_depth(session));
    error = loader_start(db, contacts, wake, session, &view->loader, err);
    if (error == ERR_OK) {
        error = pictures_start(wake, session, &view->pictures, err);
        if (error == ERR_OK) {
            error = tui_session_run(session, view->ui,
                                    (TuiSessionLoop){ .event = take_event, .tick = tick, .draw = view_draw,
                                                      .images = pictures_answered, .context = view },
                                    err);
            pictures_stop(view->pictures);
        }
        loader_stop(view->loader);
    }
    tui_session_close(session);
    Err unsent;
    Error sent = wait_for_send(view, &unsent);
    if (error == ERR_OK && sent != ERR_OK) {
        error = err_set(err, sent, "%s", unsent.msg);
    }
    *interrupted = view->ending != END_QUIT;
    view_destroy(view);
    arena_destroy(arena);
    return error;
}
