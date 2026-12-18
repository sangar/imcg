# imcg roadmap

Someone on a Mac installs one binary, grants their terminal Full Disk Access, and can list their iMessage chats, read a chat's history, follow new messages as they arrive and send a text, all from the shell. It is the job [steipete/imsg](https://github.com/steipete/imsg) does in Swift, done in C23 on libmc at Modern C Level 2.

It is not a Messages.app replacement: it never writes to `chat.db`, never injects into Messages.app and uses no private frameworks. This file covers the one `imcg` repository.

Checked on 2026-12-18

## Focus

The POC passed on 13 November. The TUI is done, imcg takes imsg's command lines and prints its output, as [PLAN.md](PLAN.md) sets out, and links in messages open from the TUI. Next:

1. **Photos in the TUI:** each photo shown under its message, where the terminal can show pictures. See [Images in the TUI](#images-in-the-tui).

Videos, GIFs and the rest of [Later](#later) wait until photos show.

## Principles

- **Read-only, always.** `chat.db` is opened with `SQLITE_OPEN_READONLY`, never with `immutable=1`, which would hide new rows.
- **No private messages in the repository.** Test blobs come only from synthetic messages sent to yourself. The 100-message check runs locally and nothing from it is committed.
- **Untrusted input goes through one decoder.** Recipient and text reach `osascript` as `argv` (`on run argv`), never spliced into the script. The typedstream decoder checks every length before it reads.
- **Apple's formats stay in this project.** The typedstream decoder lives in `src/`, not libmc, until a second project needs it.

## Where we are

All four commands work against Messages.app, checked by hand on 13 November. `send` also takes a chat's name, as Messages shows it, and sends to that chat by its guid from `chat.db`.

`watch` was planned on libmc's `watch.h`, but FSEvents reports a file's change only when its writer closes it, and SQLite, like Messages.app, keeps `chat.db-wal` open. A test caught it: events arrived only by luck, left over from creating the fixture. `watch` polls instead, which costs one indexed query every 250 ms.

| Repository | State | Last commit | Tests |
|---|---|---|---|
| imcg | Photos, GIFs and videos in the TUI, on unmerged libtui and libmc | 18 December 2026 | 210 checks, green |

## Proof of concept

Now. This proves the four risky assumptions with the smallest CLI that exercises them. The bar is imsg's `chats`, `history`, `watch` and `send`, without its JSON output, RPC mode or attachments.

| Command | Does |
|---|---|
| `imcg chats` | Lists the latest chats with id, name and last message date |
| `imcg history <chat-id>` | Prints messages with time, sender and text |
| `imcg watch` | Prints new messages as they arrive |
| `imcg send <to> <text>` | Sends a text message to one handle |

```text
imcg/
├── src/
│   ├── main.c            the one translation unit, argv dispatch
│   ├── chatdb/           SQLite wrapper and test fixture writer, the only place including sqlite3.h
│   ├── typedstream.c/.h  attributedBody decoder
│   ├── watch_cmd.c       polls for rows above the last ROWID
│   └── send.c            spawns /usr/bin/osascript through libmc's process API
├── tests/
├── tools/build.c
├── deps.lock             libmc, SQLite amalgamation
└── README.md
```

- **Target:** `macos-aarch64` only, since Messages.app exists only on macOS. The README says so.
- **Dates:** `message.date` is nanoseconds since 2001-01-01, converted once in `src/chatdb/chatdb.c`.
- **Names:** a 1:1 chat has an empty `display_name`, so it shows the handle. Contact names wait; see [Later](#later).

1. [x] **Skeleton.** `tools/build.c` with `build`, `test`, `check`, `ci`, `install` and `uninstall`, adapted from the dns project's, and libmc pinned at `91d7b0b`. `./nob ci` green on an empty `main` on 13 November.
2. [x] **Typedstream decoder.** `src/typedstream.c` pulls out the first string, checking the header, every length and UTF-8; done on 13 November. Fixtures are synthetic bodies archived with `NSArchiver` by `tools/typedstream_fixtures.m`, covering æ, ø, å, an emoji and 1-, 2- and 4-byte lengths. Still unproven against bodies Messages wrote; the 100-message check in step 3 settles that.
3. [x] **`chats` and `history`.** Done on 13 November, except the check against real messages.
   1. [x] **Pin SQLite.** The contract rules out the `libsqlite3` macOS ships, so the 3.54.1 amalgamation is pinned as source, as gasamedia and qr do, and compiled once per build mode.
   2. [x] **Read while Messages.app writes.** `src/chatdb/chatdb.c` opens read-only; a test reads rows a still-open writer left in the WAL.
   3. [x] **Hide reaction rows** with `associated_message_type = 0`.
   4. [x] **Test against a real SQLite fixture** written by `src/chatdb/fixture.c`, no stubs.
   5. [x] **Explain a failed open** with the Full Disk Access hint, seen on a shell without it.
   6. [x] **Check 100 real messages by hand.** Matched Messages.app on 13 November. Run `imcg chats` and `imcg history <id>` from a terminal with Full Disk Access and compare with Messages.app. Only you can do this; nothing from it is committed.
4. [x] **`watch`.** Done on 13 November, and seen printing an incoming message within a second. `src/watch_cmd.c` reads the messages above the last seen ROWID every 250 ms and prints them with their chat id. Tested against a fixture with a writer that stays open; not yet run against Messages.app.
5. [x] **`send`.** Built on 13 November; delivery is checked by hand, since it cannot be tested automatically.
   1. [x] **Run the script with data as arguments.** `src/send.c` runs `/usr/bin/osascript -e <script> -- <to> <text>`. The `--` matters: without it a recipient such as `-e …` is read as a second script, which a test with real `osascript` shows.
   2. [x] **Explain a refused Automation permission** (error -1743) with a hint, as for Full Disk Access.
   3. [x] **Deliver to one phone number and one email handle,** done on 13 November; run by you; the first send asks for the Automation permission.
6. [x] **`./nob ci`** green under the sanitizers, with 33 checks and no checker findings, on 13 November.

Done when:

- `history` shows the same text as Messages.app for 100 recent messages, including ones with an empty `text` column.
- `watch` prints an incoming message within a second.
- `send` delivers to one phone number and one email handle.

## Output for scripts

Done on 13 November, ahead of the POC sign-off, because it is the most useful thing imsg has that imcg did not.

- [x] **JSON output.** `--json` on `chats`, `history` and `watch` prints one object per line, with UTC times in RFC 3339 and a null `sender` for your own messages, as imsg's NDJSON does. Formatting lives in `src/cli.c` and is tested line by line.
- [x] **Choose how much and which chat.** `--limit` on `chats` and `history` (defaults 20 and 50) and `--chat-id` on `watch`. A limit or id that is not a positive number, or overflows, is an error, not a default.
- [x] **imsg's command lines and output,** done on 21 November: the flags, text lines and JSON fields of imsg's `chats`, `history`, `watch` and `send`, replacing the JSON above, as [PLAN.md](PLAN.md) sets out with where imcg still differs.

## Contact names

- [x] **Contact names** instead of handles, done on 13 November. `src/chatdb/contacts.c` reads the Contacts app's `AddressBook-v22.abcddb` files read-only; numbers match on their last 8 digits, since Contacts often leaves out the country code. A chat without a display name is named after its participants, as in Messages. A missing permission opens its System Settings pane.

## Attachments

- [x] **Attachments** listed with their full path after the text in `history` and `watch`, and as `attachments` in JSON, done on 13 November. The U+FFFC placeholder Messages puts in the text is left out.

## Edited, unsent and tapbacks

- [x] **Edited and unsent messages** marked `(edited)` and `(unsent)` in `history` and `watch`, from `date_edited` and `date_retracted`, and as `edited` and `unsent` in JSON, done on 13 November.
- [x] **Tapbacks** shown after the message they react to in `history`, replayed so one taken back or replaced is gone, and reported as they happen by `watch`, done on 13 November. Only tapbacks on a message's first part are matched.

## TUI

- [x] **A full-screen TUI** (`imcg` with no arguments), done on 13 November: chats on the left with unread marks kept in memory, the open chat's last 300 messages on the right, an input line that sends on a worker thread, and updates every 250 ms. `src/tui.c` is tested by feeding keys and comparing what the screen shows. Older history beyond 300 messages and mouse support are not done.
- [x] **The TUI on libtui,** done on 17 December: panes with focus, a filter for the chats, a search in the messages, a message box with readline's keys, a help dialog, hints and errors on the last line, and the terminal's own colours. `src/loader.c` reads `chat.db` on a thread of its own, since a read takes 30 to 200 ms in a database of 300,000 messages. `q` quits; Esc no longer does. The mouse stayed off, so the terminal could still select text, until 18 December: a click now opens a chat, goes to a pane and, for videos, will play one, and selecting text takes the terminal's own modifier, such as Shift-drag.
- [x] **Links in the messages,** done on 18 December: URLs, and the names of attachments on disk, are OSC 8 hyperlinks, which the terminal opens. Attachments show their name instead of their path, and a link preview's `.pluginPayloadAttachment` file is left out, since its URL is in the text. libmc's `LogBuffer` ([libmc#86](https://github.com/sangar/libmc/pull/86)) and libtui's styled text ([libtui#13](https://github.com/sangar/libtui/pull/13)) keep the links; Rex was seen to receive them, but opening one by a click is not checked yet.
- [x] **Contact names voted across accounts:** the name with the most weight wins, since the same person often has cards in several accounts. An account weighs its number of cards, halved for each month since its database last changed, so the main account in use outvotes small and abandoned ones.

## System messages

- [x] **System messages** shown in `history`, `watch` and the TUI instead of an empty line: location sharing started or stopped, members added or removed, the group renamed, left or its photo changed, an audio message kept and FaceTime calls, and as `event`, `member`, `member_name` and `group_title` in JSON, done on 14 November.

## Send a file

- [x] **`send <to> [<text>] [--file <path>]`** sends a file, a text or both to a handle or chat through the same AppleScript `send`, the file first, given as a POSIX file by its absolute path, built on 14 November. A missing file or a directory is refused before anything is sent.
- [x] **Send to a chat by the name `chats` shows,** so a 1:1 chat is found by the person's contact name, not only a group chat by its display name.
- [x] **Copy the file under `~/Library/Messages/Attachments/imcg/`** before sending, as imsg does: from the Desktop, Messages sent an image as a generic file without its contents. Copies are kept, since Messages uploads after `send` returns, so `~/Library/Messages/Attachments/imcg/` grows by one copy per file sent; nothing cleans it up yet.
- [x] **Deliver an image,** checked by hand on 14 November: it shows as an image on other devices.

## Read and unread

- [x] **Unread counts and read marks** from `chat.db`, done on 14 November: `unread` on each chat and `read` on each message in JSON, where `read` on one of yours means the recipient read it, which needs their read receipts. The TUI marks chats with unread messages from the start, clears a mark when you move to the chat, but not for the chat shown at start, only in memory, since imcg never writes `chat.db`, marks each received message not yet read with a dot, and puts "read" after your newest message once it is read. The text output of `chats` and `history` is unchanged.

## Merged chats

- [x] **A person's chats merged,** done on 13 November: 1:1 chats by phone number over iMessage and SMS and by email show as one, as in Messages, in `chats`, `history`, `watch` and the TUI. Handles are the same person when a card holds both or cards share one; a number with no card still merges across services. Named and group chats stay apart. Sending goes to the newest of the merged chats.

## Images in the TUI

Now. Messages.app shows each photo in the conversation; the TUI shows only its name. The bar is a photo under its message, sized to the pane, in a terminal that speaks kitty's graphics protocol, such as Rex, kitty or Ghostty, and the name as now everywhere else.

1. [x] **Rows of different heights in libtui's list,** so a message with a photo takes the rows it needs. In libtui #14 on 18 December, with a message taller than the pane read a line or a page at a time, and in #16 rows that sit at the bottom and wrapped styled text with search marks.
2. [x] **Know whether the terminal shows pictures,** by asking with kitty's `a=q` query in libmc's `reply.h` (libmc #87) and reporting the answer from libtui's session (libtui #15), with the cell size in pixels from `tui_session_cell`. Rex answers OK.
3. [x] **Thumbnails from ImageIO,** upright, at most twice the pixels of 8 lines on the longer side, made on a thread in `src/pictures.c` and the 48 last found kept in memory. ImageIO's headers clash with libtui's `Rect` and libmc's `Style`, so the decoder compiles apart, as `src/platform/thumbnail_darwin.c`.
4. [x] **The messages pane on the list,** a message per row, scrolling a line at a time as the log did, with `/`, `n` and `N` scrolling to the matching message. A synthetic chat showed its photo in Rex on 18 December. A first try moved a selection from message to message instead, which no chat app does; libtui #16 added the list's `scroll` for it.
5. [x] **GIFs that move,** and animated PNG and WebP: every frame decoded with its delay, made smaller to keep one animation within 8 MB, and the next sent when its time comes, on 18 December. The pictures kept are put away past 192 MB as well as past 48.
6. [x] **A video's first frame,** read with AVFoundation in `src/platform/video_darwin.m`, the one Objective-C file, which turns and scales frames as the video is meant to be seen, on 18 December.
7. [x] **A click plays a video in place,** and another stops it: `src/playing.c` reads 15 frames a second, 8 ahead, on a thread of its own, and a list in libtui says where in a row a click lands (`TuiListSpec.click`, on its `list-clicks` branch), on 18 December. A video plays without sound, and stops at its end. A ▶ over its first frame tells it from a photo: the frame lies under the text, with libtui's `TuiImage.z` (libtui #18, on libmc #88, which adds kitty's `z`).
8. [ ] **Pin libtui's master** once libmc #87 and #88 and libtui #14 to #18 are merged; imcg pins their merge on libtui's `imcg-images` branch, on libmc's `imcg-images`, until then.

## Feature ideas

The bar is [imsg](https://github.com/steipete/imsg): everything it does without private frameworks is listed here, by value for the complexity it adds.

### Worth doing soon

Nothing yet; pick from Later.

### Later

- **Send a tapback.** imsg does it through Automation alone, without private frameworks; check how before planning it.
- **Search history** for text across chats. Needs decoded bodies, so it cannot be one SQL `LIKE` on `text`; it decodes as it scans, or keeps an index.
- **SMS** to numbers without iMessage, through Text Message Forwarding on the paired iPhone, by picking the SMS account in the send script.
- **`stats`:** messages and media per chat and over time, as imsg has.
- **Shell completions** for zsh, bash and fish.
- **Homebrew install** from a tap, with signed release builds, once the POC passes.

### Not now

- **Waking on writes instead of polling,** with kqueue's `EVFILT_VNODE` and `NOTE_WRITE` on `chat.db-wal`, added to libmc's `watch.h`. imsg combines file events with a polling fallback. Revisit if polling shows up in battery use.
- **Group sends.** AppleScript addressing of group chats is unreliable; revisit if someone needs it.
- **JSON-RPC mode** (`rpc`) and model-ready help (`completions llm`), as imsg has. Revisit when a program, not a person, is the main user.
- **Linux builds that read a copied `chat.db`,** as imsg ships. Revisit if someone wants to read an archive away from the Mac; it needs the Linux targets this file leaves out.

### Not doing

- **Injecting into Messages.app or using IMCore.** Private frameworks break between macOS releases and need SIP turned off. Out with them go imsg's typing indicators, read receipts, rich sends, editing and unsending, stickers, polls, chat management and `chat-create`.
- **Writing to `chat.db`.** Messages.app owns it.

## Open questions

- **Typedstream depth:** a full decoder, or only enough to pull out the first `NSString`? Leaning minimal; the 100-message check decides, and the decoder widens only if it fails.
- **Why imcg over imsg:** past the POC, is a C binary on libmc reason enough to keep going? Decided after the POC by whether imcg is used day to day instead of imsg.
