#pragma once

#include "mc/core/base.h"

enum { VIDEO_FRAME_MS = 66 }; // 15 frames a second

// Playing reads a video's frames on a thread of its own, a few ahead of when
// they show, at least VIDEO_FRAME_MS apart from when the first comes.
typedef struct Playing Playing;

// VideoFrame is the frame read number, from 0, of a video, at_ms into it,
// width by height pixels as RGB, three bytes each in rows from the top.
typedef struct VideoFrame {
    uint64_t number;
    int64_t at_ms;
    int width;
    int height;
    uint8_t *rgb;
} VideoFrame;

// playing_start starts reading the video in the file at path, at most max_side
// pixels on its longer side. ready, called on the thread with context, says a
// frame was read, or that the last was.
[[nodiscard]] Error playing_start(String path, int max_side, void (*ready)(void *context), void *context,
                                  Playing **playing, Err *err);
String playing_path(const Playing *playing);
// playing_frame is the frame to show at now_ms, or nullptr before the first
// has come, and next_ms when the one after shows: INT64_MAX while it is late,
// until ready says it came. It stays until the next call.
const VideoFrame *playing_frame(Playing *playing, int64_t now_ms, int64_t *next_ms);
// playing_ended says whether the last frame has shown VIDEO_FRAME_MS at
// now_ms, or the file held no video.
bool playing_ended(Playing *playing, int64_t now_ms);
// playing_stop stops the thread and frees the video.
void playing_stop(Playing *playing);
