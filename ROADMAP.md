# imcg roadmap

Someone on a Mac installs one binary, grants their terminal Full Disk Access, and can list their iMessage chats, read a chat's history, follow new messages as they arrive and send a text, all from the shell. It is the job [steipete/imsg](https://github.com/steipete/imsg) does in Swift, done in C23 on libmc at Modern C Level 2.

It is not a Messages.app replacement: it never writes to `chat.db`, never injects into Messages.app and uses no private frameworks. This file covers the one `imcg` repository.

Checked on 2026-11-13

## Focus

Nothing is built. The next stage is a proof of concept (POC) that shows the riskiest parts hold, in this order:

1. **Readable message bodies:** decode `attributedBody` in plain C. See [Proof of concept](#proof-of-concept), step 2.
2. **Reading a live database:** `chats` and `history` against `chat.db` while Messages.app writes to it.
3. **Following and sending:** `watch` within about a second, and `send` through `osascript`.

Everything under [Feature ideas](#feature-ideas) waits until the POC passes.

## Principles

- **Read-only, always.** `chat.db` is opened with `SQLITE_OPEN_READONLY`, never with `immutable=1`, which would hide new rows.
- **No private messages in the repository.** Test blobs come only from synthetic messages sent to yourself. The 100-message check runs locally and nothing from it is committed.
- **Untrusted input goes through one decoder.** Recipient and text reach `osascript` as `argv` (`on run argv`), never spliced into the script. The typedstream decoder checks every length before it reads.
- **Apple's formats stay in this project.** The typedstream decoder lives in `src/`, not libmc, until a second project needs it.

## Where we are

The build skeleton exists: `./nob ci` builds an empty `imcg` against libmc.

| Repository | State | Last commit | Tests |
|---|---|---|---|
| imcg | Skeleton | 13 November 2026 | Empty, green |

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
│   ├── chatdb.c/.h       SQLite wrapper, the only file including sqlite3.h
│   ├── typedstream.c/.h  attributedBody decoder
│   ├── watch_cmd.c       watch.h events, then rows above the last ROWID
│   └── send.c            spawns /usr/bin/osascript through libmc's process API
├── tests/
├── tools/build.c
├── deps.lock             libmc, SQLite amalgamation
└── README.md
```

- **Target:** `macos-aarch64` only, since Messages.app exists only on macOS. The README says so.
- **Dates:** `message.date` is nanoseconds since 2001-01-01, converted once in `chatdb.c`.
- **Names:** a 1:1 chat has an empty `display_name`, so it shows the handle. Contact names wait; see [Later](#later).

1. [x] **Skeleton.** `tools/build.c` with `build`, `test`, `check`, `ci`, `install` and `uninstall`, adapted from the dns project's, and libmc pinned at `91d7b0b`. `./nob ci` green on an empty `main` on 13 November.
2. [ ] **Typedstream decoder.** Newer messages have an empty `text` column and keep the body in `attributedBody`, an `NSArchiver` typedstream. Write it test-first against blobs from synthetic messages sent to yourself, covering æ, ø, å, an emoji, and a body long enough to need the multi-byte length form. [crabstep](https://docs.rs/crabstep), the Rust decoder behind imessage-exporter, is the reference. If this fails, the POC stops here.
3. [ ] **`chats` and `history`.**
   1. [ ] **Pin SQLite** after a `c-libraries` decision report: the amalgamation as source, or the `libsqlite3` macOS ships.
   2. [ ] **Read while Messages.app writes.** Open read-only in WAL mode and run queries while messages arrive.
   3. [ ] **Hide reaction rows.** Tapbacks are their own rows with `associated_message_type` not 0; filter them out until [tapbacks](#later) are shown properly.
   4. [ ] **Test against a real SQLite fixture** built with the needed tables, no stubs.
   5. [ ] **Explain a failed open.** Print the Full Disk Access hint.
4. [ ] **`watch`.** Watch `~/Library/Messages` with libmc's `watch.h`, debounce with `debounce.h` (writes land in `chat.db-wal`), then query rows above the last seen ROWID.
5. [ ] **`send`.** Checked by hand, since it cannot be tested automatically. The first send triggers the Automation permission prompt for Messages.app; a refusal prints a hint, as for Full Disk Access.
6. [ ] **`./nob ci`** green under the sanitizers.

Done when:

- `history` shows the same text as Messages.app for 100 recent messages, including ones with an empty `text` column.
- `watch` prints an incoming message within a second.
- `send` delivers to one phone number and one email handle.

## Feature ideas

### Worth doing soon

- **JSON output** (`--json`) on `chats`, `history` and `watch`, so scripts and agents can use it, as imsg has.
- **Edited and unsent messages** shown as such. macOS 13 and later keep edits in `message_summary_info` and mark unsent ones with `date_retracted`.

### Later

- **Contact names** instead of handles, read from the AddressBook database.
- **Tapbacks** shown on the message they react to.
- **Attachments** listed with their path under `~/Library/Messages/Attachments`.

### Not now

- **Group sends.** AppleScript addressing of group chats is unreliable; revisit if someone needs it.
- **JSON-RPC mode** as imsg has. Revisit when a program, not a person, is the main user.

### Not doing

- **Injecting into Messages.app or using IMCore.** Private frameworks break between macOS releases and need SIP changes. Typing indicators and sending reactions are out with them.
- **Writing to `chat.db`.** Messages.app owns it.

## Open questions

- **Typedstream depth:** a full decoder, or only enough to pull out the first `NSString`? Leaning minimal; the 100-message check decides, and the decoder widens only if it fails.
- **Why imcg over imsg:** past the POC, is a C binary on libmc reason enough to keep going? Decided after the POC by whether imcg is used day to day instead of imsg.
