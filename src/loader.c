#include "loader.h"

#include "mc/concurrency/queue.h"
#include "mc/platform/platform.h"

#include "watch_cmd.h"

enum { CHAT_LIMIT = 200, MESSAGE_LIMIT = 300 };

struct Loader {
    Arena *arena;
    ChatDb *db;
    const Contacts *contacts;
    void (*ready)(void *context);
    void *context;
    Queue *requests;
    Queue *loaded;
    Thread thread;
};

// Request asks for a chat's messages, or for the thread to stop. It lives in
// its own arena.
typedef struct Request {
    Arena *arena;
    bool stop;
    int64_t chat_id;
    int64_t *ids;
    size_t id_count;
} Request;

// Following is what the loader's thread keeps between reads.
typedef struct Following {
    MessageWatch watch;
    bool watching;
    bool chats_loaded;
    Request *open; // the chat whose messages to load, or nullptr
} Following;

static Request *request_for(const Chat *chat)
{
    Arena *arena = arena_create(0);
    Request *request = arena_push(arena, sizeof *request);
    *request = (Request){ .arena = arena, .chat_id = chat->id, .id_count = chat->id_count };
    request->ids = arena_push(arena, (chat->id_count + 1) * sizeof *request->ids);
    for (size_t i = 0; i < chat->id_count; i++) {
        request->ids[i] = chat->ids[i];
    }
    return request;
}

static void set_open(Following *following, Request *request)
{
    if (following->open != nullptr) {
        arena_destroy(following->open->arena);
    }
    following->open = request;
}

static Loaded *loaded_create(LoadedKind kind)
{
    Arena *arena = arena_create(0);
    Loaded *loaded = arena_push(arena, sizeof *loaded);
    *loaded = (Loaded){ .arena = arena, .kind = kind };
    return loaded;
}

// hand_over gives loaded away, or frees it when reading it failed.
static void hand_over(Loader *loader, Loaded *loaded, Error error)
{
    if (error != ERR_OK || !queue_push(loader->loaded, loaded)) {
        arena_destroy(loaded->arena);
        return;
    }
    loader->ready(loader->context);
}

[[nodiscard]] static Error load_messages(Loader *loader, const Request *open, Err *err)
{
    Loaded *loaded = loaded_create(LOADED_MESSAGES);
    loaded->chat_id = open->chat_id;
    Error error = chatdb_history(loader->db, loaded->arena, open->ids, open->id_count, MESSAGE_LIMIT,
                                 &(MessageFilter){ 0 }, &loaded->messages, &loaded->message_count, err);
    for (size_t i = 0; error == ERR_OK && i < loaded->message_count; i++) {
        contacts_name_people(loader->contacts, loaded->arena, &loaded->messages[i]);
    }
    hand_over(loader, loaded, error);
    return error;
}

// load_chats also brings the open chat up to date with the chats now merged in it.
[[nodiscard]] static Error load_chats(Loader *loader, Following *following, const Message *arrived, size_t count,
                                      Err *err)
{
    Loaded *loaded = loaded_create(LOADED_CHATS);
    loaded->arrived = arena_push(loaded->arena, (count + 1) * sizeof *loaded->arrived);
    for (size_t i = 0; i < count; i++) {
        if (!arrived[i].from_me) {
            loaded->arrived[loaded->arrived_count++] = arrived[i].chat_id;
        }
    }
    Error error = contacts_chats(loader->db, loader->contacts, loaded->arena, CHAT_LIMIT, &loaded->chats,
                                 &loaded->chat_count, err);
    if (error == ERR_OK && following->open != nullptr) {
        const Chat *open = contacts_chat_with_id(loaded->chats, loaded->chat_count, following->open->chat_id);
        if (open != nullptr) {
            set_open(following, request_for(open));
        }
    }
    hand_over(loader, loaded, error);
    return error;
}

// follow loads the chats and the open one's messages the first time, and
// again when messages have arrived.
[[nodiscard]] static Error follow(Loader *loader, Following *following, Arena *scratch, Err *err)
{
    Error error = ERR_OK;
    if (!following->watching) {
        error = message_watch_open(loader->db, nullptr, 0, (MessageFilter){ 0 }, 0, &following->watch, err);
        following->watching = error == ERR_OK;
    }
    Message *arrived = nullptr;
    size_t count = 0;
    if (error == ERR_OK) {
        error = message_watch_next(&following->watch, scratch, &arrived, &count, err);
    }
    if (error != ERR_OK || (count == 0 && following->chats_loaded)) {
        return error;
    }
    error = load_chats(loader, following, arrived, count, err);
    if (error == ERR_OK && following->open != nullptr) {
        error = load_messages(loader, following->open, err);
    }
    following->chats_loaded = error == ERR_OK;
    return error;
}

// next_request waits up to timeout_ms for a request and returns the newest,
// since a chat moved past need not load, or nullptr.
static Request *next_request(Loader *loader, int64_t timeout_ms)
{
    Request *newest = nullptr;
    void *item;
    while (queue_pop_timeout(loader->requests, newest == nullptr ? timeout_ms : 0, &item)) {
        if (newest != nullptr) {
            arena_destroy(newest->arena);
        }
        newest = item;
    }
    return newest;
}

static void *run_loader(void *argument)
{
    Loader *loader = argument;
    Following following = { 0 };
    Request *request = nullptr;
    for (int64_t wait_ms = 0; (request = next_request(loader, wait_ms)) == nullptr || !request->stop;
         wait_ms = WATCH_POLL_MS) {
        Arena *scratch = arena_create(0);
        Err err;
        Error error;
        if (request != nullptr) {
            set_open(&following, request);
            error = load_messages(loader, request, &err);
        } else {
            error = follow(loader, &following, scratch, &err);
        }
        if (error != ERR_OK) {
            Loaded *failure = loaded_create(LOADED_FAILURE);
            failure->err = err;
            hand_over(loader, failure, ERR_OK);
        }
        arena_destroy(scratch);
    }
    arena_destroy(request->arena);
    set_open(&following, nullptr);
    return nullptr;
}

static void free_queues(Loader *loader)
{
    Loaded *loaded;
    while ((loaded = loader_take(loader, 0)) != nullptr) {
        arena_destroy(loaded->arena);
    }
    queue_destroy(loader->requests);
    queue_destroy(loader->loaded);
    arena_destroy(loader->arena);
}

static void push_request(Loader *loader, Request *request)
{
    if (!queue_push(loader->requests, request)) {
        arena_destroy(request->arena);
    }
}

Error loader_start(ChatDb *db, const Contacts *contacts, void (*ready)(void *context), void *context, Loader **loader,
                   Err *err)
{
    Arena *arena = arena_create(0);
    Loader *started = arena_push(arena, sizeof *started);
    *started = (Loader){ .arena = arena, .db = db, .contacts = contacts, .ready = ready, .context = context,
                         .requests = queue_create(), .loaded = queue_create() };
    Error error = thread_start(&started->thread, run_loader, started, err);
    if (error != ERR_OK) {
        free_queues(started);
        return error;
    }
    *loader = started;
    return ERR_OK;
}

void loader_open_chat(Loader *loader, const Chat *chat)
{
    push_request(loader, request_for(chat));
}

Loaded *loader_take(Loader *loader, int64_t timeout_ms)
{
    void *item;
    return queue_pop_timeout(loader->loaded, timeout_ms, &item) ? item : nullptr;
}

void loader_stop(Loader *loader)
{
    Request *stop = request_for(&(Chat){ 0 });
    stop->stop = true;
    push_request(loader, stop);
    chatdb_interrupt(loader->db);
    thread_join(&loader->thread);
    free_queues(loader);
}
