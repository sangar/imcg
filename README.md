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

Dependencies are pinned in `deps.lock` and fetched by the build.
