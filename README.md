# imcg

Reads, watches and sends iMessages from the shell. See [ROADMAP.md](ROADMAP.md).

## Sent files

`imcg send <to> --file <path>` copies the file to `~/Library/Messages/Attachments/imcg/` first, since Messages sends a file it cannot read as a generic file without its contents. The copies are never removed, so that directory grows with every file sent; delete old ones by hand.

## Build

```sh
cc tools/build.c -o nob
./nob          # ./imcg
./nob ci       # checks, tests and the release build
./nob install  # to ~/.local/bin, or $PREFIX/bin
```

## Profile

```text
Language:   C23
Compilers:  clang >= 18
Level:      Modern C Level 2
Targets:    macos-aarch64 only; Messages.app and chat.db exist only on macOS.
```

Dependencies are pinned in `deps.lock` and fetched by the build.
