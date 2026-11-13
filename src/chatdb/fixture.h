#pragma once

#include <stdint.h>

#include "mc/core/arena.h"
#include "mc/text/str.h"

// ChatDbFixture writes a chat.db with the tables and columns imcg reads, as
// Messages.app does, for tests. It aborts on any SQLite failure.
typedef struct ChatDbFixture ChatDbFixture;

// FixtureMessage is one message row. A NULL text leaves the column NULL; reaction
// is associated_message_type, 0 for an ordinary message; attachment is a
// filename, as chat.db keeps it, or NULL for none.
typedef struct FixtureMessage {
    int64_t id;
    int64_t chat;
    const char *text;
    String body;
    int64_t handle;
    int64_t seconds;
    bool from_me;
    int reaction;
    const char *attachment;
} FixtureMessage;

// chatdb_fixture_open creates path in WAL mode with handles 1 and 2, the
// unnamed chat 1 and the chat 2 named "Hiking", and keeps it open.
ChatDbFixture *chatdb_fixture_open(Arena *arena, const char *path);
void chatdb_fixture_add(ChatDbFixture *fixture, FixtureMessage message);
void chatdb_fixture_close(ChatDbFixture *fixture);
