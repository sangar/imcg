// ImageIO's headers declare Rect and Style as libtui and libmc do, so this file
// is compiled on its own.

#include "thumbnail.h"

#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <string.h>

// upright_image is the picture in the file at path, turned upright and scaled
// down to at most max_side pixels on its longer side, or nullptr.
static CGImageRef upright_image(const char *path, int max_side)
{
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(nullptr, (const UInt8 *)path, (CFIndex)strlen(path), false);
    if (url == nullptr) {
        return nullptr;
    }
    CGImageSourceRef source = CGImageSourceCreateWithURL(url, nullptr);
    CFRelease(url);
    if (source == nullptr) {
        return nullptr;
    }
    CFNumberRef side = CFNumberCreate(nullptr, kCFNumberIntType, &max_side);
    const void *keys[] = { kCGImageSourceCreateThumbnailFromImageAlways, kCGImageSourceCreateThumbnailWithTransform,
                           kCGImageSourceThumbnailMaxPixelSize };
    const void *values[] = { kCFBooleanTrue, kCFBooleanTrue, side };
    CFDictionaryRef options = CFDictionaryCreate(nullptr, keys, values, 3, &kCFTypeDictionaryKeyCallBacks,
                                                 &kCFTypeDictionaryValueCallBacks);
    CGImageRef image = CGImageSourceCreateThumbnailAtIndex(source, 0, options);
    CFRelease(options);
    CFRelease(side);
    CFRelease(source);
    return image;
}

// draw_rgbx draws image over black into pixels, four bytes each: red, green,
// blue and one unused.
static bool draw_rgbx(CGImageRef image, size_t width, size_t height, uint8_t *pixels)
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
    return true;
}

bool thumbnail_decode(Arena *arena, const char *path, int max_side, Thumbnail *thumbnail)
{
    CGImageRef image = upright_image(path, max_side);
    if (image == nullptr) {
        return false;
    }
    size_t width = CGImageGetWidth(image);
    size_t height = CGImageGetHeight(image);
    uint8_t *pixels = arena_push(arena, width * height * 4);
    bool drawn = width > 0 && height > 0 && draw_rgbx(image, width, height, pixels);
    CGImageRelease(image);
    if (!drawn) {
        return false;
    }
    for (size_t i = 0; i < width * height; i++) {
        memmove(pixels + 3 * i, pixels + 4 * i, 3);
    }
    *thumbnail = (Thumbnail){ (int)width, (int)height, pixels };
    return true;
}
