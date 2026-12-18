// ImageIO's headers declare Rect and Style as libtui and libmc do, so this file
// is compiled on its own.

#include "thumbnail.h"

#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <math.h>
#include <string.h>

enum {
    FRAMES_MAX = 1000,
    MIN_SIDE = 32,       // the smallest an animation's frames are scaled to
    DEFAULT_DELAY_MS = 100,
    MIN_DELAY_MS = 20,   // a frame said to show for less shows for DEFAULT_DELAY_MS, as in browsers
};

static CGImageSourceRef open_source(const char *path)
{
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(nullptr, (const UInt8 *)path, (CFIndex)strlen(path), false);
    if (url == nullptr) {
        return nullptr;
    }
    CGImageSourceRef source = CGImageSourceCreateWithURL(url, nullptr);
    CFRelease(url);
    return source;
}

// upright_frame is frame index of source, turned upright and scaled down to at
// most max_side pixels on its longer side, or nullptr.
static CGImageRef upright_frame(CGImageSourceRef source, size_t index, int max_side)
{
    CFNumberRef side = CFNumberCreate(nullptr, kCFNumberIntType, &max_side);
    const void *keys[] = { kCGImageSourceCreateThumbnailFromImageAlways, kCGImageSourceCreateThumbnailWithTransform,
                           kCGImageSourceThumbnailMaxPixelSize };
    const void *values[] = { kCFBooleanTrue, kCFBooleanTrue, side };
    CFDictionaryRef options = CFDictionaryCreate(nullptr, keys, values, 3, &kCFTypeDictionaryKeyCallBacks,
                                                 &kCFTypeDictionaryValueCallBacks);
    CGImageRef image = CGImageSourceCreateThumbnailAtIndex(source, index, options);
    CFRelease(options);
    CFRelease(side);
    return image;
}

// seconds_in is the positive number at key in the dictionary at kind in properties, or 0.
static double seconds_in(CFDictionaryRef properties, CFStringRef kind, CFStringRef key)
{
    CFDictionaryRef format = CFDictionaryGetValue(properties, kind);
    CFNumberRef number = format != nullptr ? CFDictionaryGetValue(format, key) : nullptr;
    double seconds = 0;
    return number != nullptr && CFNumberGetValue(number, kCFNumberDoubleType, &seconds) && seconds > 0 ? seconds : 0;
}

// delay_ms is how long frame index of an animated GIF, PNG or WebP shows.
static int delay_ms(CGImageSourceRef source, size_t index)
{
    CFDictionaryRef properties = CGImageSourceCopyPropertiesAtIndex(source, index, nullptr);
    if (properties == nullptr) {
        return DEFAULT_DELAY_MS;
    }
    const CFStringRef keys[][2] = {
        { kCGImagePropertyGIFDictionary, kCGImagePropertyGIFUnclampedDelayTime },
        { kCGImagePropertyGIFDictionary, kCGImagePropertyGIFDelayTime },
        { kCGImagePropertyPNGDictionary, kCGImagePropertyAPNGUnclampedDelayTime },
        { kCGImagePropertyPNGDictionary, kCGImagePropertyAPNGDelayTime },
        { kCGImagePropertyWebPDictionary, kCGImagePropertyWebPUnclampedDelayTime },
        { kCGImagePropertyWebPDictionary, kCGImagePropertyWebPDelayTime },
    };
    double seconds = 0;
    for (size_t i = 0; i < sizeof keys / sizeof *keys && seconds == 0; i++) {
        seconds = seconds_in(properties, keys[i][0], keys[i][1]);
    }
    CFRelease(properties);
    int ms = (int)lround(seconds * 1000);
    return ms < MIN_DELAY_MS ? DEFAULT_DELAY_MS : ms;
}

// draw_rgb draws image over black into pixels, width by height, as RGB.
static bool draw_rgb(CGImageRef image, size_t width, size_t height, uint8_t *pixels)
{
    memset(pixels, 0, width * height * 4);
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef context = CGBitmapContextCreate(pixels, width, height, 8, width * 4, srgb,
                                                 (CGBitmapInfo)kCGImageAlphaNoneSkipLast | kCGBitmapByteOrder32Big);
    CGColorSpaceRelease(srgb);
    if (context == nullptr) {
        return false;
    }
    CGContextDrawImage(context, CGRectMake(0, 0, (CGFloat)width, (CGFloat)height), image);
    CGContextRelease(context);
    for (size_t i = 0; i < width * height; i++) {
        memmove(pixels + 3 * i, pixels + 4 * i, 3);
    }
    return true;
}

// frame_side is the longest side frame_count frames can have within budget,
// at the four bytes a pixel takes while drawn, and max_side for a still.
static int frame_side(size_t frame_count, int max_side, size_t budget)
{
    if (frame_count < 2) {
        return max_side;
    }
    int side = (int)sqrt((double)budget / (4.0 * (double)frame_count));
    side = side < MIN_SIDE ? MIN_SIDE : side;
    return side < max_side ? side : max_side;
}

// add_frame decodes frame index of source into thumbnail and reports whether
// it is as large as the first.
static bool add_frame(Arena *arena, CGImageSourceRef source, size_t index, int side, Thumbnail *thumbnail)
{
    CGImageRef image = upright_frame(source, index, side);
    if (image == nullptr) {
        return false;
    }
    size_t width = CGImageGetWidth(image);
    size_t height = CGImageGetHeight(image);
    if (index == 0) {
        thumbnail->width = (int)width;
        thumbnail->height = (int)height;
    }
    bool fits = width > 0 && height > 0 && (int)width == thumbnail->width && (int)height == thumbnail->height;
    uint8_t *pixels = fits ? arena_push(arena, width * height * 4) : nullptr;
    bool drawn = fits && draw_rgb(image, width, height, pixels);
    CGImageRelease(image);
    if (drawn) {
        thumbnail->frames[thumbnail->frame_count] = pixels;
        thumbnail->delays_ms[thumbnail->frame_count] = delay_ms(source, index);
        thumbnail->frame_count++;
    }
    return drawn;
}

bool thumbnail_decode(Arena *arena, const char *path, int max_side, size_t budget, Thumbnail *thumbnail)
{
    CGImageSourceRef source = open_source(path);
    if (source == nullptr) {
        return false;
    }
    size_t count = CGImageSourceGetCount(source);
    count = count < FRAMES_MAX ? count : FRAMES_MAX;
    int side = frame_side(count, max_side, budget);
    *thumbnail = (Thumbnail){ .frames = arena_push(arena, (count + 1) * sizeof *thumbnail->frames),
                              .delays_ms = arena_push(arena, (count + 1) * sizeof *thumbnail->delays_ms) };
    for (size_t i = 0; i < count && add_frame(arena, source, i, side, thumbnail); i++) {
    }
    CFRelease(source);
    return thumbnail->frame_count > 0;
}
