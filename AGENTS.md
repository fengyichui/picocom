# picocom (this fork)

Minimal dumb-terminal emulator. This is the `fengyichui/picocom` fork (upstream: `npat-efault/picocom`), a single C program with plain `make` — no autoconf, no dependencies beyond a C library and POSIX termios. Version lives in the Makefile's `VERSION` line, not in source.

## Build

    make

The Makefile *is* the build config: compile-time features are toggled by commenting/uncommenting `CPPFLAGS` lines directly in it (custom baudrate, UUCP/flock locking, linenoise history, inotify, high baud). After editing it:

    make clean && make

Note: this fork hard-codes `-DNO_CUSTOM_BAUD` (upstream enables it by default), and adds `custbaud_bsd.o`/`termios2.o` to the link regardless of platform.

## Test / verify

There is no test framework. Two kinds of tests exist:

- `make test-rfc2217` and `make test-hexdump` — small C test binaries, run the resulting executable directly.
- `python3 tests/test_reconnect.py` — integration test of the fork's custom features (profiles, `--auto-connect latest|new`, `--color`, `--no-reconnect`, `--version`). It rebuilds picocom itself, drives it over PTYs, creates `~/mock_home`, and prints `ALL TESTS PASSED SUCCESSFULLY!` on success. Requires Linux PTY support and a writable `$HOME`. This is the test to run when touching `picocom.c` option handling or the `--auto-connect`/profile/config-file code — none of that exists upstream. Note: its `test_profile_resolution` check currently fails on this checkout even on an unmodified tree (pre-existing linenoise echo-format mismatch); the other cases pass.

## Source layout

Flat directory, no subdirectories except `linenoise-1.0/` (vendored line-editing library, built as part of `make`) and `bash_completion/`. `picocom.c` (~3.5k lines) holds option parsing, config-file/profile loading, and the main loop. `term.c` owns termios port setup; `rfc2217.c` the Telnet/RFC2217 network-serial client; `custbaud*.c`/`termios2.c` custom-baudrate ioctl shims. `pcasc`/`pcxm`/`pcym`/`pczm` are example wrapper scripts (ascii-xfr, {x,y,z}modem) shipped as-is.

Fork-specific behavior to preserve when editing:

- INI-style config with profiles: `~/.config/picocom/config` (or `$XDG_CONFIG_HOME`), named profiles usable as `picocom <profile>`.
- `--auto-connect latest|new` scans `/sys/class/tty` for the most-recent/new device; testable via the `PICOCOM_SYS_CLASS_TTY` env var pointing at a mock directory.
- `--color` (bold/none/256-color index/list) and `NO_COLOR` env support.

## Docs

Man page source is `picocom.1.md`; `make doc` regenerates `picocom.1`/`.html`/`.pdf` via pandoc/groff with the author's personal `~/.pandoc` templates — don't expect that target to run on this machine; edit `picocom.1.md` and note that regeneration is manual.

## Style

C, K&R-ish, 4-space indent, no trailing whitespace, LF line endings (`.editorconfig`).
