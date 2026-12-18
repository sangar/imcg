#pragma once

#include <stdint.h>

#include "mc/core/arena.h"
#include "mc/text/str.h"

// ChatDbFixture writes a chat.db with the tables and columns imcg reads, as
// Messages.app does, for tests. It aborts on any SQLite failure.
typedef struct ChatDbFixture ChatDbFixture;

// FixtureMessage is one message row. A NULL text leaves the column NULL; reaction
// is associated_message_type, 0 for an ordinary message; attachment is a
// filename, as chat.db keeps it, or NULL for none. Every message's guid is
// "msg-<id>"; a tapback names the message it reacts_to by id, and emoji is the
// one picked for a custom tapback. read sets is_read and date_read, as for a
// message you have read or one of yours the recipient has, both at the message's
// time, as are edited and unsent. replies_to names the thread's first message
// by id. Your own messages went through me@example.com, and every attachment
// is a 2048-byte photo.heic.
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
    const char *attachment_type; // image/heic when nullptr
    bool edited;
    bool unsent;
    int64_t reacts_to;
    const char *emoji;
    int item_type;
    int share_status;
    int group_action;
    const char *group_title;
    int64_t other_handle;
    bool read;
    int64_t replies_to;
} FixtureMessage;

// chatdb_fixture_open creates path in WAL mode with handles 1 and 2, the
// unnamed chat 1 and the chat 2 named "Hiking", and keeps it open.
ChatDbFixture *chatdb_fixture_open(Arena *arena, const char *path);
void chatdb_fixture_add(ChatDbFixture *fixture, FixtureMessage message);
void chatdb_fixture_close(ChatDbFixture *fixture);
