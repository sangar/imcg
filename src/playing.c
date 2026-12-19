#include "playing.h"

#include <stdatomic.h>

#include "mc/concurrency/queue.h"
#include "mc/platform/platform.h"

#include "platform/video.h"

enum { FRAMES_AHEAD = 8 };

struct Playing {
    Arena *arena;
    Arena *frames; // the thread's while it reads
    String path;
    int max_side;
    void (*ready)(void *context);
    void *context;
    Queue *read;  // frames read, in order
    Queue *spent; // frames shown, to read the next into
    atomic_bool finished;
    Thread thread;
    VideoFrame *coming; // read and not yet shown
    VideoFrame *shown;
    int64_t start_ms; // when frame 0 shows
};

static VideoFrame *new_frame(Arena *arena, int width, int height)
{
    VideoFrame *frame = arena_push(arena, sizeof *frame);
    *frame = (VideoFrame){ .width = width, .height = height,
                           .rgb = arena_push(arena, (size_t)width * (size_t)height * 3) };
    return frame;
}

static void *run_playing(void *argument)
{
    Playing *playing = argument;
    int width;
    int height;
    Video *video = video_open(str_cstr(playing->frames, playing->path), playing->max_side, VIDEO_FRAME_MS, &width,
                              &height);
    for (uint64_t number = 0; video != nullptr; number++) {
        VideoFrame *frame = number < FRAMES_AHEAD ? new_frame(playing->frames, width, height) : queue_pop(playing->spent);
        if (frame == nullptr || !video_read(video, frame->rgb, &frame->at_ms)) {
            break;
        }
        frame->number = number;
        if (!queue_push(playing->read, frame)) {
            break;
        }
        playing->ready(playing->context);
    }
    video_close(video);
    atomic_store(&playing->finished, true);
    playing->ready(playing->context);
    return nullptr;
}

Error playing_start(String path, int max_side, void (*ready)(void *context), void *context, Playing **playing,
                    Err *err)
{
    Arena *arena = arena_create(0);
    Playing *started = arena_push(arena, sizeof *started);
    *started = (Playing){ .arena = arena, .frames = arena_create(0), .path = str_copy(arena, path),
                          .max_side = max_side, .ready = ready, .context = context, .read = queue_create(),
                          .spent = queue_create() };
    Error error = thread_start(&started->thread, run_playing, started, err);
    if (error != ERR_OK) {
        queue_destroy(started->read);
        queue_destroy(started->spent);
        arena_destroy(started->frames);
        arena_destroy(arena);
        return error;
    }
    *playing = started;
    return ERR_OK;
}

String playing_path(const Playing *playing)
{
    return playing->path;
}

// next_read is the frame read after the one shown, or nullptr while there is none.
static VideoFrame *next_read(Playing *playing)
{
    void *frame;
    if (playing->coming == nullptr && queue_pop_timeout(playing->read, 0, &frame)) {
        playing->coming = frame;
    }
    return playing->coming;
}

// ends_at is when the frame shown gives way to the one after: when that shows
// once it is read, and at least a frame's time after it shows until then.
static int64_t ends_at(Playing *playing)
{
    const VideoFrame *next = next_read(playing);
    return playing->start_ms + (next != nullptr ? next->at_ms : playing->shown->at_ms + VIDEO_FRAME_MS);
}

const VideoFrame *playing_frame(Playing *playing, int64_t now_ms, int64_t *next_ms)
{
    VideoFrame *next;
    while ((next = next_read(playing)) != nullptr) {
        if (playing->shown == nullptr) {
            playing->start_ms = now_ms - next->at_ms;
        }
        if (playing->start_ms + next->at_ms > now_ms) {
            break;
        }
        if (playing->shown != nullptr && !queue_push(playing->spent, playing->shown)) {
            break;
        }
        playing->shown = next;
        playing->coming = nullptr;
    }
    *next_ms = INT64_MAX;
    if (playing->shown != nullptr) {
        int64_t after = ends_at(playing);
        *next_ms = after > now_ms ? after : INT64_MAX;
    }
    return playing->shown;
}

bool playing_ended(Playing *playing, int64_t now_ms)
{
    bool finished = atomic_load(&playing->finished);
    if (!finished || next_read(playing) != nullptr) {
        return false;
    }
    return playing->shown == nullptr || ends_at(playing) <= now_ms;
}

void playing_stop(Playing *playing)
{
    queue_close(playing->spent);
    queue_close(playing->read);
    thread_join(&playing->thread);
    queue_destroy(playing->read);
    queue_destroy(playing->spent);
    arena_destroy(playing->frames);
    arena_destroy(playing->arena);
}
