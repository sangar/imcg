#pragma once

#include <stdint.h>

// Video reads a video's frames in order, turned upright and scaled down.
typedef struct Video Video;

// video_open opens the video in the file at path, a C string, to read frames
// at least frame_ms apart, width by height pixels, at most max_side on the
// longer side.
// It returns nullptr when the file holds no video macOS reads. Any thread may
// call it, and the functions below, on one video at a time.
Video *video_open(const char *path, int max_side, int frame_ms, int *width, int *height);
// video_read reads the next frame into rgb as RGB, three bytes a pixel in rows
// from the top, and when in the video it shows, and reports whether there was
// one. A frame the same as the one before is left out.
bool video_read(Video *video, uint8_t *rgb, int64_t *at_ms);
void video_close(Video *video);
