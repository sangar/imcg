#include "pictures.h"

#include <stdatomic.h>

#include "mc/concurrency/queue.h"
#include "mc/platform/platform.h"

#include "platform/thumbnail.h"

// PICTURES_MAX stays under the 64 pictures a libtui screen holds.
enum { PICTURES_MAX = 48 };

// Decoding is one picture asked of the thread and given back, in an arena of
// its own that the thread owns until then.
typedef struct Decoding {
    Arena *arena;
    String path;
    int max_side;
    bool decoded;
    Thumbnail thumbnail;
} Decoding;

// Picture is one file's picture. Its arena holds its path and pixels, and is
// the Decoding's while that is with the thread.
typedef struct Picture {
    Arena *arena;
    String path;
    bool loading;
    TuiImage image; // id 0 when it cannot be shown
    uint64_t used;  // when it was last found
} Picture;

struct Pictures {
    Arena *arena;
    void (*ready)(void *context);
    void *context;
    Queue *requests;
    Queue *decoded;
    atomic_bool stopping;
    Thread thread;
    Picture kept[PICTURES_MAX];
    Picture put_away[PICTURES_MAX];
    size_t put_away_count;
    uint64_t finds;
    uint32_t next_id;
};

static void *run_pictures(void *argument)
{
    Pictures *pictures = argument;
    Decoding *decoding;
    while ((decoding = queue_pop(pictures->requests)) != nullptr) {
        if (atomic_load(&pictures->stopping)) {
            arena_destroy(decoding->arena);
            continue;
        }
        const char *path = str_cstr(decoding->arena, decoding->path);
        decoding->decoded = thumbnail_decode(decoding->arena, path, decoding->max_side, &decoding->thumbnail);
        if (!queue_push(pictures->decoded, decoding)) {
            arena_destroy(decoding->arena);
            continue;
        }
        pictures->ready(pictures->context);
    }
    return nullptr;
}

Error pictures_start(void (*ready)(void *context), void *context, Pictures **pictures, Err *err)
{
    Arena *arena = arena_create(0);
    Pictures *started = arena_push(arena, sizeof *started);
    *started = (Pictures){ .arena = arena, .ready = ready, .context = context, .requests = queue_create(),
                           .decoded = queue_create() };
    Error error = random_bytes(&started->next_id, sizeof started->next_id, err);
    if (error == ERR_OK) {
        error = thread_start(&started->thread, run_pictures, started, err);
    }
    if (error != ERR_OK) {
        queue_destroy(started->requests);
        queue_destroy(started->decoded);
        arena_destroy(arena);
        return error;
    }
    *pictures = started;
    return ERR_OK;
}

// put_away frees picture, or keeps it for pictures_tidy while the screen may show it.
static void put_away(Pictures *pictures, Picture *picture)
{
    if (picture->image.id != 0) {
        pictures->put_away[pictures->put_away_count++] = *picture;
    } else {
        arena_destroy(picture->arena);
    }
    *picture = (Picture){ 0 };
}

// room is a place for one more picture: a free one, or the one found longest
// ago, put away; nullptr while every one is being decoded.
static Picture *room(Pictures *pictures)
{
    Picture *oldest = nullptr;
    for (size_t i = 0; i < PICTURES_MAX; i++) {
        Picture *picture = &pictures->kept[i];
        if (picture->arena == nullptr) {
            return picture;
        }
        if (!picture->loading && (oldest == nullptr || picture->used < oldest->used)) {
            oldest = picture;
        }
    }
    if (oldest != nullptr && pictures->put_away_count < PICTURES_MAX) {
        put_away(pictures, oldest);
        return oldest;
    }
    return nullptr;
}

static Picture *ask_for(Pictures *pictures, String path, int max_side)
{
    Picture *picture = room(pictures);
    if (picture == nullptr) {
        return nullptr;
    }
    Arena *arena = arena_create(0);
    Decoding *decoding = arena_push(arena, sizeof *decoding);
    *decoding = (Decoding){ .arena = arena, .path = str_copy(arena, path), .max_side = max_side };
    if (!queue_push(pictures->requests, decoding)) {
        arena_destroy(arena);
        return nullptr;
    }
    *picture = (Picture){ .arena = arena, .path = decoding->path, .loading = true };
    return picture;
}

const TuiImage *pictures_find(Pictures *pictures, String path, int max_side, bool *loading)
{
    Picture *found = nullptr;
    for (size_t i = 0; i < PICTURES_MAX && found == nullptr; i++) {
        Picture *picture = &pictures->kept[i];
        found = picture->arena != nullptr && str_equal(picture->path, path) ? picture : nullptr;
    }
    found = found != nullptr ? found : ask_for(pictures, path, max_side);
    *loading = found == nullptr || found->loading;
    if (found == nullptr || found->loading || found->image.id == 0) {
        return nullptr;
    }
    found->used = ++pictures->finds;
    return &found->image;
}

// next_id is a picture id for the terminal, never 0.
static uint32_t next_id(Pictures *pictures)
{
    pictures->next_id = pictures->next_id + 1 != 0 ? pictures->next_id + 1 : 1;
    return pictures->next_id;
}

bool pictures_take(Pictures *pictures)
{
    bool took = false;
    void *item;
    while (queue_pop_timeout(pictures->decoded, 0, &item)) {
        Decoding *decoding = item;
        took = true;
        for (size_t i = 0; i < PICTURES_MAX; i++) {
            Picture *picture = &pictures->kept[i];
            if (picture->arena != decoding->arena) {
                continue;
            }
            picture->loading = false;
            const Thumbnail *thumbnail = &decoding->thumbnail;
            if (decoding->decoded) {
                size_t bytes = (size_t)thumbnail->width * (size_t)thumbnail->height * 3;
                picture->image = (TuiImage){ .id = next_id(pictures), .kind = TUI_IMAGE_RGB,
                                             .size = { thumbnail->width, thumbnail->height },
                                             .data = { (const char *)thumbnail->rgb, bytes } };
            }
        }
    }
    return took;
}

void pictures_tidy(Pictures *pictures, Screen *screen)
{
    for (size_t i = 0; i < pictures->put_away_count; i++) {
        tui_image_forget(screen, pictures->put_away[i].image.id);
        arena_destroy(pictures->put_away[i].arena);
    }
    pictures->put_away_count = 0;
}

// pictures_stop frees each picture the thread has given back; those still
// with it are freed with its queues.
void pictures_stop(Pictures *pictures)
{
    atomic_store(&pictures->stopping, true);
    queue_close(pictures->requests);
    thread_join(&pictures->thread);
    queue_close(pictures->decoded);
    void *item;
    while (queue_pop_timeout(pictures->decoded, 0, &item)) {
        arena_destroy(((Decoding *)item)->arena);
    }
    for (size_t i = 0; i < PICTURES_MAX; i++) {
        if (pictures->kept[i].arena != nullptr && !pictures->kept[i].loading) {
            arena_destroy(pictures->kept[i].arena);
        }
    }
    for (size_t i = 0; i < pictures->put_away_count; i++) {
        arena_destroy(pictures->put_away[i].arena);
    }
    queue_destroy(pictures->requests);
    queue_destroy(pictures->decoded);
    arena_destroy(pictures->arena);
}
