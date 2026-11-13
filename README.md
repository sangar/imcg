# imcg

Reads, watches and sends iMessages from the shell. See [ROADMAP.md](ROADMAP.md).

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
