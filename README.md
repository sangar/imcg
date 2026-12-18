# imcg

Reads, watches and sends iMessages from the shell. See [ROADMAP.md](ROADMAP.md).

## Usage

The command lines and output are imsg's; see [PLAN.md](PLAN.md) for the flags and fields, and where imcg differs.

```sh
imcg                                   # full-screen TUI
imcg chats --limit 10 --json
imcg history --chat-id 42 --limit 20 --attachments --json
imcg watch --chat-id 42 --reactions --json
imcg send --to "+4712345678" --text "on my way"
imcg send --chat-id 42 --file ~/Desktop/photo.jpg
```

imcg's older forms still work: `imcg history 42` and `imcg send <to> [<text>] [--file <path>]`.

## Full-screen view

`imcg` without arguments shows the chats, the open chat's messages and a box to write in. It needs a terminal of at least 60×15; without one it exits 2, and `chats`, `history`, `watch` and `send` do the same from a script. `?` lists the keys of the focused pane.

| Key | Action |
|---|---|
| `↑` `↓` or `j` `k`, `g` `G`, `PgUp` `PgDn`, `Ctrl-U` `Ctrl-D` | Move through the chats, or scroll the messages |
| `Tab` `Shift-Tab`, or a click | Next, previous pane; a click opens a chat |
| `Enter` | Write a message; in the box, send it |
| `/` | Filter the chats, or search the messages, then `n` `N` for older and newer matches |
| `Esc` | Clear the filter or search, or go back to the chats |
| `q` | Quit; asks first when a message is written but not sent |
| `Ctrl-C` `Ctrl-Z` | Quit at once with exit code 130; suspend |

URLs in messages, and the names of attachments on disk, are links the terminal opens; a link preview shows only its URL. In a terminal that shows pictures in kitty's graphics protocol, such as Rex, kitty or Ghostty, each photo shows under its message, at most 8 lines high, a GIF moves, and a video shows its first frame with a ▶ over it, and plays without sound when it is clicked. imcg takes the mouse, so the terminal selects text only with its modifier held while dragging: Shift in kitty and Ghostty, Option in iTerm2.

It is drawn in the terminal's own colours, or with `NO_COLOR` in none. A message still being sent when you quit is finished first, after the terminal is back.

## Sent files

`imcg send <to> --file <path>` copies the file to `~/Library/Messages/Attachments/imcg/` first, since Messages sends a file it cannot read as a generic file without its contents. The copies are never removed, so that directory grows with every file sent; delete old ones by hand.

## Build

```sh
cc tools/build.c -o nob
./nob          # ./imcg
./nob ci       # checks, tests and the release build
./nob install  # to ~/.local/bin, or $PREFIX/bin
./nob --help   # every command and flag
```

The steps go to stderr, as a live list in a terminal and a line each otherwise; `--verbose` shows the commands. It exits 1 when a step fails, 2 for a wrong command line and 130 after Ctrl-C.

## Profile

```text
Language:   C23
Compilers:  clang >= 18
Level:      Modern C Level 2
Targets:    macos-aarch64 only; Messages.app and chat.db exist only on macOS.
```

Dependencies are pinned in `deps.lock` and fetched by the build: [libtui](https://github.com/sangar/libtui), which pins the [libmc](https://github.com/sangar/libmc) it is built on, and SQLite.
