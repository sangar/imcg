# Plan: imsg's input and output

imcg takes the same command lines as [steipete/imsg](https://github.com/steipete/imsg) for the commands they share, and prints the same text and NDJSON, so a script written for imsg runs against imcg. Mapped from imsg's `main` on 21 November 2026; where imsg's code and its docs disagree, imcg follows the code.

## Scope

In: `chats`, `history`, `watch` and `send`, the part of imsg that needs no private frameworks.

Out, as in [ROADMAP.md](ROADMAP.md#not-doing): everything that needs IMCore or the bridge (`read`, `typing`, `edit`, `unsend`, polls, stickers, `chat-*`, `--bb-events`), and also `rpc`, `stats`, `search`, `group`, `react`, `completions`, `--convert-attachments` (needs ffmpeg), `--region`, `--no-sms-fallback`, URL-preview folding, poll fields and send receipt checks.

imcg keeps its own forms, `history <chat-id>` and `send <to> [<text>] [--file <path>]`, merged chats and the TUI.

## Input

| Command | imsg flags imcg takes |
|---|---|
| all but `send` | `--json`, `--db <path>`, `--no-contacts` |
| `chats` | `--limit <n>` (20), `--unread-only` |
| `history` | `--chat-id <id>`, `--limit <n>` (50), `--participants <handle>...`, `--start <iso>` (inclusive), `--end <iso>` (exclusive), `--attachments` |
| `watch` | `--chat-id <id>`, `--since-rowid <id>`, `--participants`, `--start`, `--end`, `--attachments`, `--reactions`, `--debounce <duration>` |
| `send` | `--to <handle\|name>`, `--chat-id <id>`, `--chat-identifier <id>`, `--chat-guid <guid>`, `--text <text>`, `--file <path>`, `--service imessage\|sms\|auto`, `--json` |

`--participants` takes handles up to the next flag. `--debounce` takes `ms`, `s`, `m`, `h` and compounds such as `2s500ms`, a bare number being seconds; imcg polls, so it sets the poll interval (default 250ms).

## Output

Times are UTC RFC 3339 with milliseconds, `2026-11-21T10:00:00.000Z`, in text and JSON.

Text:

```text
chats    [<id>] <name> (<identifier>) last=<time>
history  <time> [sent|recv] <sender>: <body>
watch    the same, and for a tapback: <time> [recv] <sender> added|removed <emoji> reaction to <guid>
send     sent
```

`<body>` is `[unsent]`, `[edited] <text>` or the text; imcg's system message text where the text is empty. `history` prints the newest first. A message with attachments is followed by `  (<n> attachment[s])`, or with `--attachments` one line per file: `  attachment: name=<name> mime=<mime> missing=<bool> path=<path>`.

JSON, one object per line; strings that do not apply are left out, not null:

- **Chat:** `id`, `name` (display name, else identifier), `identifier`, `guid`, `service`, `last_message_at`, `display_name` (always, empty for none), `contact_name`, `is_group`, `participants`, `account_id`, `account_login`, `last_addressed_handle`, `unread_count`.
- **Message:** `id`, `chat_id`, `chat_identifier`, `chat_guid`, `chat_name`, `participants`, `is_group`, `guid`, `reply_to_guid`, `thread_originator_guid`, `destination_caller_id`, `sender` (your `destination_caller_id` for your own), `sender_name`, `is_from_me`, `text`, `created_at`, `attachments`, `reactions`, `is_read` and `date_read` (received only), `edited_at`, `unsent_at`; plus imcg's `event`, `member`, `member_name` and `group_title` when set.
- **Attachment:** `filename`, `transfer_name`, `uti`, `mime_type`, `total_bytes`, `is_sticker`, `original_path`, `missing`.
- **Reaction** in `reactions`: `id`, `type`, `emoji`, `sender`, `sender_name`, `is_from_me`, `created_at`.
- **Tapback event** from `watch --reactions`: the message object plus `is_reaction`, `reaction_type`, `reaction_emoji`, `is_reaction_add`, `reacted_to_guid`.
- **Send:** `{"status":"sent"}`.

This replaces imcg's own JSON and text output; the TUI is unchanged.

## Known differences

- **Merged chats.** `id` and `chat_id` are the merged chat's, the newest of a person's chats, as imcg has always shown them; imsg lists each chat.db chat.
- **Your own message's `sender`** is empty when chat.db has no `destination_caller_id`; imsg falls back to the row's handle, which for a 1:1 chat is the recipient.
- **`--debounce`** below 10ms polls every 10ms, so 0 does not spin.
- **`--start` and `--end`** take years 1970 to 2200.
- **`--service auto`** is iMessage; imsg picks SMS for a handle chat.db has only seen over SMS, and retries a failed iMessage text over SMS.
- **Unsent** comes only from `date_retracted`; imsg also reads retracted parts from `message_summary_info`.
- **`watch` reports no edits or unsends** of earlier messages (`type: "edited"`), only new rows.
- **`send` does not wait for the row** in chat.db to confirm delivery, and prints no `id` or `guid`.

## Steps

Each step ends with `./nob ci` green and a commit.

1. [x] **Read what imsg prints.** `chatdb.c` reads the chat's identifier, service, account fields, the message's guid, thread originator, destination caller id, edit, unsend and read times, attachment metadata, and each tapback's id, type, sender and time. The fixture gains the columns. Check: fixture tests read each field back.
2. [x] **Parse imsg's flags.** `cli_parse` takes the table above, keeping the old forms. Check: one parse test per command, and a malformed value is an error.
3. [x] **Print chats and messages as imsg does.** `cli_format_chat` and `cli_format_message` give imsg's text and JSON. Check: lines compared whole against imsg's format.
4. [x] **Filter.** `--db`, `--no-contacts`, `--unread-only`, `--participants`, `--start`, `--end` and `--attachments`. Check: fixture tests per filter.
5. [x] **Watch.** `--since-rowid`, tapbacks only with `--reactions` and printed as imsg does, `--debounce` as the poll interval. Check: watch tests against a fixture with an open writer.
6. [x] **Send.** `--to`, `--chat-id`, `--chat-identifier`, `--chat-guid`, `--text`, `--file`, `--service`, printing `sent` or `{"status":"sent"}`. Check: parse tests; delivery by hand.
7. [x] **Docs.** README and ROADMAP describe the new command lines.
