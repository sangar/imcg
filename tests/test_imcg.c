#include <stdio.h>
#include <string.h>

#include "mc/core/base.h"
#include "mc/platform/platform.h"

#include "../src/typedstream.c"

typedef struct Checks {
    size_t run;
    size_t failed;
} Checks;

static void check(Checks *checks, bool passed, const char *what)
{
    checks->run++;
    if (!passed) {
        checks->failed++;
        fprintf(stderr, "FAIL %s\n", what);
    }
}

static String read_fixture(Arena *arena, const char *name, const char *extension)
{
    char path[256];
    snprintf(path, sizeof path, "tests/fixtures/%s.typedstream%s", name, extension);
    String contents = { 0 };
    Err err;
    if (file_read_all(arena, S(path), &contents, &err) != ERR_OK) {
        fprintf(stderr, "cannot read %s: %s\n", path, err.msg);
    }
    return contents;
}

static bool decodes_fixture(Arena *arena, const char *name)
{
    String text;
    return typedstream_text(read_fixture(arena, name, ""), &text, nullptr) == ERR_OK &&
           str_equal(text, read_fixture(arena, name, ".txt"));
}

static bool rejects(String blob)
{
    String text;
    return typedstream_text(blob, &text, nullptr) == ERR_PARSE;
}

static void bodies_are_decoded(Checks *checks, Arena *arena)
{
    check(checks, decodes_fixture(arena, "ascii"), "ASCII text decodes");
    check(checks, decodes_fixture(arena, "norwegian"), "æ, ø and å decode");
    check(checks, decodes_fixture(arena, "emoji"), "an emoji with a skin tone decodes");
    check(checks, decodes_fixture(arena, "long"), "a body with a 2-byte length decodes");
    check(checks, decodes_fixture(arena, "very_long"), "a body with a 4-byte length decodes");
}

static void bad_blobs_are_rejected(Checks *checks, Arena *arena)
{
    String blob = read_fixture(arena, "norwegian", "");
    check(checks, rejects(S("")), "an empty blob is rejected");
    check(checks, rejects(str_slice(blob, 1, blob.len)), "a blob without the header is rejected");
    check(checks, rejects(str_slice(blob, 0, 0x50)), "a body cut short is rejected");
    check(checks, rejects(str_slice(blob, 0, 0x49)), "a blob cut before its length is rejected");

    String long_blob = read_fixture(arena, "long", "");
    check(checks, rejects(str_slice(long_blob, 0, 0x4a)), "a 2-byte length cut short is rejected");

    char *invalid = arena_push(arena, blob.len);
    memcpy(invalid, blob.data, blob.len);
    invalid[0x4b] = (char)0xff;
    check(checks, rejects((String){ invalid, blob.len }), "a body that is not UTF-8 is rejected");
}

int main(void)
{
    Arena *arena = arena_create(0);
    Checks checks = { 0 };
    bodies_are_decoded(&checks, arena);
    bad_blobs_are_rejected(&checks, arena);
    arena_destroy(arena);
    printf("%zu checks, %zu failed\n", checks.run, checks.failed);
    return checks.failed == 0 ? 0 : 1;
}
