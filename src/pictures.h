#pragma once

#include "tui/image.h"

// Pictures decodes the photos attached to messages on a thread of its own,
// small enough to show in a few lines, and keeps the ones last found: the
// terminal holds no more of them than libtui can show at once.
typedef struct Pictures Pictures;

// pictures_start starts the thread. ready, called on it with context, says a
// picture can be taken.
[[nodiscard]] Error pictures_start(void (*ready)(void *context), void *context, Pictures **pictures, Err *err);
// pictures_find is the picture in the file at path, at most max_side pixels on
// its longer side, or nullptr while it is decoded, which the first call asks
// for, and when it cannot be. loading says which. An animation is at its frame
// for now_ms, and next_ms when the next shows; a still's next_ms is INT64_MAX.
const TuiImage *pictures_find(Pictures *pictures, String path, int max_side, int64_t now_ms, int64_t *next_ms,
                              bool *loading);
// pictures_play plays the video in the file at path in place of its first
// frame, which pictures_find gives while it plays, and stops the one playing.
// When that is the one at path, it only stops it. A video stops at its end.
[[nodiscard]] Error pictures_play(Pictures *pictures, String path, int max_side, Err *err);
// pictures_playing says whether the video in the file at path plays.
bool pictures_playing(const Pictures *pictures, String path);
// pictures_take takes what the thread decoded and reports whether there was
// any, or whether a video plays.
bool pictures_take(Pictures *pictures);
// pictures_tidy takes the pictures put away to make room off screen and frees
// them. Call it once screen is drawn.
void pictures_tidy(Pictures *pictures, Screen *screen);
// pictures_stop stops the thread and frees the pictures.
void pictures_stop(Pictures *pictures);
