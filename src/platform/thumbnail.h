#pragma once

#include "mc/core/arena.h"

// Thumbnail is a picture's pixels as RGB, three bytes each in rows from the top.
typedef struct Thumbnail {
    int width;
    int height;
    uint8_t *rgb;
} Thumbnail;

// thumbnail_decode reads the picture in the file at path, a C string, turned
// upright and scaled down to at most max_side pixels on its longer side, into
// arena. It returns false when the file holds no picture macOS reads. Any
// thread may call it.
bool thumbnail_decode(Arena *arena, const char *path, int max_side, Thumbnail *thumbnail);
