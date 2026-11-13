#include "typedstream.h"

#include <stdint.h>
#include <string.h>

#include "mc/text/utf8.h"

// A typedstream starts with its signature and system version 1000.
static const char TYPEDSTREAM_HEADER[] = "\x04\x0bstreamtyped\x81\xe8\x03";
// An NSString writes its characters as one C string, type "+".
static const char STRING_TYPE_TAG[] = "\x84\x01+";
// Integers below 0x80 are one byte; these tags announce a little-endian
// 2-byte or 4-byte integer.
enum { INT16_TAG = 0x81, INT32_TAG = 0x82 };

static bool starts_with(String s, size_t at, const char *prefix, size_t prefix_len)
{
    return at <= s.len && s.len - at >= prefix_len && memcmp(s.data + at, prefix, prefix_len) == 0;
}

static bool find(String s, const char *needle, size_t needle_len, size_t *at)
{
    for (size_t i = 0; i < s.len; i++) {
        if (starts_with(s, i, needle, needle_len)) {
            *at = i;
            return true;
        }
    }
    return false;
}

static bool read_length(String s, size_t *at, size_t *length)
{
    if (*at >= s.len) {
        return false;
    }
    const uint8_t *bytes = (const uint8_t *)s.data;
    uint8_t tag = bytes[(*at)++];
    size_t width = tag == INT16_TAG ? 2 : tag == INT32_TAG ? 4 : 0;
    if (width == 0) {
        *length = tag;
        return tag < 0x80;
    }
    if (s.len - *at < width) {
        return false;
    }
    *length = 0;
    for (size_t i = 0; i < width; i++) {
        *length |= (size_t)bytes[*at + i] << (8 * i);
    }
    *at += width;
    return true;
}

Error typedstream_text(String blob, String *text, Err *err)
{
    size_t header_len = sizeof TYPEDSTREAM_HEADER - 1;
    if (!starts_with(blob, 0, TYPEDSTREAM_HEADER, header_len)) {
        return err_set(err, ERR_PARSE, "not a typedstream");
    }
    size_t at;
    if (!find(blob, STRING_TYPE_TAG, sizeof STRING_TYPE_TAG - 1, &at)) {
        return err_set(err, ERR_PARSE, "typedstream holds no string");
    }
    at += sizeof STRING_TYPE_TAG - 1;
    size_t length;
    if (!read_length(blob, &at, &length) || blob.len - at < length) {
        return err_set(err, ERR_PARSE, "typedstream string is cut short");
    }
    String found = str_slice(blob, at, at + length);
    if (!utf8_is_valid(found)) {
        return err_set(err, ERR_PARSE, "typedstream string is not UTF-8");
    }
    *text = found;
    return ERR_OK;
}
