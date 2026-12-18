#include "pictures.h"

#include <stdatomic.h>
#include <string.h>

#include "mc/concurrency/queue.h"
#include "mc/platform/platform.h"

#include "platform/thumbnail.h"
#include "platform/video.h"
#include "playing.h"

enum {
    PICTURES_MAX = 48,                 // under the 64 pictures a libtui screen holds
    PICTURES_BYTES = 192 * 1024 * 1024, // what the pictures kept take, put away beyond it
    ANIMATION_BYTES = 8 * 1024 * 1024,  // what one animation's frames take
};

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
    TuiImage image; // id 0 when it cannot be shown; data is the frame last found
    Thumbnail thumbnail;
    int64_t duration_ms; // of all its frames
    uint8_t *played;     // the frame of its video playing
    size_t bytes;
    uint64_t used; // when it was last found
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
    size_t bytes; // what the pictures kept take
    Playing *playing;
    uint64_t finds;
    uint32_t next_id;
};

// decode_poster reads the first frame of the video in the file at path as
// thumbnail_decode reads a still.
static bool decode_poster(Arena *arena, const char *path, int max_side, Thumbnail *thumbnail)
{
    int width;
    int height;
    Video *video = video_open(path, max_side, VIDEO_FRAME_MS, &width, &height);
    if (video == nullptr) {
        return false;
    }
    uint8_t **frames = arena_push(arena, sizeof *frames);
    frames[0] = arena_push(arena, (size_t)width * (size_t)height * 3);
    int64_t at_ms;
    bool read = video_read(video, frames[0], &at_ms);
    video_close(video);
    *thumbnail = (Thumbnail){ width, height, 1, frames, arena_push(arena, sizeof(int)) };
    return read;
}

// decode_picture reads the picture in the file at path, or a video's first
// frame, as thumbnail_decode reads a picture.
static bool decode_picture(Arena *arena, const char *path, int max_side, Thumbnail *thumbnail)
{
    return thumbnail_decode(arena, path, max_side, ANIMATION_BYTES, thumbnail) ||
           decode_poster(arena, path, max_side, thumbnail);
}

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
        decoding->decoded = decode_picture(decoding->arena, path, decoding->max_side, &decoding->thumbnail);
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
    pictures->bytes -= picture->bytes;
    if (picture->image.id != 0) {
        pictures->put_away[pictures->put_away_count++] = *picture;
    } else {
        arena_destroy(picture->arena);
    }
    *picture = (Picture){ 0 };
}

// room is a place for one more picture, made by putting away those found
// longest ago while every place is taken or the pictures take too much;
// nullptr while every one is being decoded.
static Picture *room(Pictures *pictures)
{
    while (true) {
        Picture *free = nullptr;
        Picture *oldest = nullptr;
        for (size_t i = 0; i < PICTURES_MAX; i++) {
            Picture *picture = &pictures->kept[i];
            if (picture->arena == nullptr) {
                free = picture;
            } else if (!picture->loading && (oldest == nullptr || picture->used < oldest->used)) {
                oldest = picture;
            }
        }
        bool fits = free != nullptr && pictures->bytes <= PICTURES_BYTES;
        if (fits || oldest == nullptr || pictures->put_away_count == PICTURES_MAX) {
            return free;
        }
        put_away(pictures, oldest);
    }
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

// show_frame makes picture's image its frame for now_ms and returns when the
// next shows.
static int64_t show_frame(Picture *picture, int64_t now_ms)
{
    const Thumbnail *thumbnail = &picture->thumbnail;
    size_t frame = 0;
    int64_t next_ms = INT64_MAX;
    if (thumbnail->frame_count > 1) {
        int64_t into = now_ms % picture->duration_ms;
        int64_t end = thumbnail->delays_ms[0];
        while (into >= end) {
            end += thumbnail->delays_ms[++frame];
        }
        next_ms = now_ms - into + end;
    }
    picture->image.data = (String){ (const char *)thumbnail->frames[frame],
                                    (size_t)thumbnail->width * (size_t)thumbnail->height * 3 };
    picture->image.version = frame;
    return next_ms;
}

static void stop_playing(Pictures *pictures)
{
    if (pictures->playing != nullptr) {
        playing_stop(pictures->playing);
        pictures->playing = nullptr;
    }
}

Error pictures_play(Pictures *pictures, String path, int max_side, Err *err)
{
    bool playing = pictures_playing(pictures, path);
    stop_playing(pictures);
    if (playing) {
        return ERR_OK;
    }
    return playing_start(path, max_side, pictures->ready, pictures->context, &pictures->playing, err);
}

bool pictures_playing(const Pictures *pictures, String path)
{
    return pictures->playing != nullptr && str_equal(playing_path(pictures->playing), path);
}

// show_playing makes picture's image the frame for now_ms of its video, which
// plays, and stops it once it has ended. The frame is copied into picture's
// arena, which the screen may borrow from until picture is put away.
static void show_playing(Pictures *pictures, Picture *picture, int64_t now_ms, int64_t *next_ms)
{
    if (playing_ended(pictures->playing, now_ms)) {
        stop_playing(pictures);
        return;
    }
    const VideoFrame *frame = playing_frame(pictures->playing, now_ms, next_ms);
    TuiImage *image = &picture->image;
    if (frame == nullptr || frame->width != image->size.width || frame->height != image->size.height) {
        return;
    }
    if (picture->played == nullptr) {
        picture->played = arena_push(picture->arena, image->data.len);
    }
    memcpy(picture->played, frame->rgb, image->data.len);
    image->data.data = (const char *)picture->played;
    image->version = frame->number + 1;
}

const TuiImage *pictures_find(Pictures *pictures, String path, int max_side, int64_t now_ms, int64_t *next_ms,
                              bool *loading)
{
    *next_ms = INT64_MAX;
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
    *next_ms = show_frame(found, now_ms);
    if (pictures_playing(pictures, path)) {
        show_playing(pictures, found, now_ms, next_ms);
    }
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
    bool took = pictures->playing != nullptr;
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
                picture->thumbnail = *thumbnail;
                picture->image = (TuiImage){ .id = next_id(pictures), .kind = TUI_IMAGE_RGB,
                                             .size = { thumbnail->width, thumbnail->height } };
                picture->bytes = thumbnail->frame_count * (size_t)thumbnail->width * (size_t)thumbnail->height * 4;
                pictures->bytes += picture->bytes;
                for (size_t frame = 0; frame < thumbnail->frame_count; frame++) {
                    picture->duration_ms += thumbnail->delays_ms[frame];
                }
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
    stop_playing(pictures);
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
