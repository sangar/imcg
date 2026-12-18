#pragma once

#include "mc/core/arena.h"

// Thumbnail is a picture's frames, one for a still, each width by height
// pixels as RGB, three bytes each in rows from the top, and shown for its
// delay in an animation.
typedef struct Thumbnail {
    int width;
    int height;
    size_t frame_count;
    uint8_t **frames;
    int *delays_ms;
} Thumbnail;

// thumbnail_decode reads the picture in the file at path, a C string, turned
// upright and scaled down to at most max_side pixels on its longer side, into
// arena: every frame of an animation, scaled down further for them to fit in
// budget bytes. It returns false when the file holds no picture macOS reads.
// Any thread may call it.
bool thumbnail_decode(Arena *arena, const char *path, int max_side, size_t budget, Thumbnail *thumbnail);
