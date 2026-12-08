# Contributing to roost

roost is a desktop app for macOS and Linux that finds your background
coding-agent sessions and shows each agent's own TUI in a terminal panel. What
it does and how to install it: [README.md](README.md).

## Build and test

The toolchain (Clang 17+, CMake 3.25+, Ninja, Qt 6.8+, Zig 0.17+) is listed in
[README.md](README.md#build-from-source). Build through the presets only:

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
```

Binaries land in `build/dev/bin/`. To run one test, run its binary
(`build/dev/bin/<test>`) or `ctest --preset dev -R '^<test>$'`.

- Tests open no window: each test binary sets `QT_QPA_PLATFORM=offscreen`
  itself if it is not set. Tests set their own state directory
  (`ROOST_CONFIG`) and do not touch your `~/.config/roost`.
- GUI tests (label `gui`, macOS only) are the exception: they open the real
  window and move the system's mouse, so they run in CI only. Without
  `ROOST_GUI_TESTS=1` they exit at once and ctest reports them as skipped.
  To run them by hand, on a machine nobody is using:
  `ROOST_GUI_TESTS=1 ctest --preset dev -L '^gui$'`.
- Presets (`CMakePresets.json`): `dev` (debug), `asan-ubsan`, `tsan`,
  `tsan-qt` (TSan against a Qt built with TSan, see `tools/build_qt_tsan.sh`),
  `release`. Sanitizers run in CI; you rarely need them locally.

Before you push:

- C++ formatting: `.clang-format`, checked by clang-format 23.1.3 in CI. The
  pre-commit hook formats staged C++ files and refuses unresolved merge
  conflicts; turn it on once with `git config core.hooksPath tools/git-hooks`.
  The same clang-format version as CI keeps the layout identical:
  `pipx install clang-format==23.1.3`.
- QML formatting: `qmlformat <file>.qml | diff <file>.qml -` prints nothing
  for each changed `.qml` (the hook does not run `qmlformat`).
- Naming and the static analyser: `clang-tidy -p build/dev --quiet
  --warnings-as-errors='*' <file>.cpp` is clean for each changed `.cpp`. CI runs
  clang-tidy 20.1.0 on Linux.

## Pull requests

- Branch from a fresh `trunk`. One topic per pull request: a large change goes
  as a series of small pull requests, each of which builds and passes on its own.
- Do not force-push or rebase a branch that is already pushed. To pick up
  `trunk`, merge it into your branch.
- Pull requests are squash-merged, and the maintainer uses the title of the
  pull request with `(#N)` as the commit title on `trunk`: write the title as
  a commit message.
- A bug fix comes with a test that fails without the fix. Tests follow
  [`.claude/rules/tests.md`](.claude/rules/tests.md): wait for a state, not
  for time.
- If a change alters behaviour that `docs/design/` describes, update the
  paragraph in the same pull request.

CI (`.github/workflows/ci.yml`) runs on every pull request:

| Check | What |
|---|---|
| `test (dev)` | debug build and the tests on macOS |
| `test (asan-ubsan)` | AddressSanitizer and UBSan build and the tests on Linux arm64 |
| `test (release)` | release build and the tests on Linux arm64 |
| `format` | clang-format for C++, qmlformat for QML |
| `tidy` | clang-tidy: naming and the static analyser |
| `gates` | the naming, plugin-link and QML-colour gates, CI and packaging scripts |
| `sdk-abi` | ABI of the native-plugin SDK against the last `sdk-v*` tag |

A change to documentation only skips the build: the checks pass without
running. A change to test sources only builds everything but runs only those
tests. ThreadSanitizer runs nightly on `trunk` (`nightly-tsan.yml`), not on
pull requests.

A test that fails in CI for a reason unrelated to your change gets an issue
with the `flaky` label and a link to the failed job; re-running the job fixes
nothing.

## Commit messages and titles

English, one line: `<area>: <what changes>`, without a trailing period. The
area is a part of the app, a component or a test:

```
Settings → Keys: group the commands by category
roostd: backend stderr as log records
log_sink_test: the append children open without rotation
```

Say what is different after the change, not what you did to get there.

## Where the rules live

The design documents are in Russian; code, comments, commit messages and pull
requests are in English.

| File | What |
|---|---|
| [CLAUDE.md](CLAUDE.md) | the project in short: stack, components, naming |
| [docs/design.md](docs/design.md) | index of the architecture, the source of truth for decisions |
| [docs/design/20-code.md](docs/design/20-code.md) | the code guideline: errors, logging, ownership, the C++/QML boundary, the SDK |
| [docs/design/19-ux.md](docs/design/19-ux.md) | how the UI behaves: dangerous actions, focus, commands, messages |
| [docs/design/16-keymap.md](docs/design/16-keymap.md) | keys; the section "Система клавиш" says which key a command gets |
| [docs/design/18-style.md](docs/design/18-style.md) | how the UI looks: colours, fonts, sizes, focus ring |
| [`.claude/rules/`](.claude/rules/) | checklists: tests, threads, docs, UI changes, release notes |

## Reporting bugs

From the app: Help → Report a Bug… on macOS (`Cmd+Shift+B`), the
"Report a Bug…" toolbar button on Linux. It writes a zip with your description
and the logs (and the settings, if you tick "Include settings") to
`~/.roost/bugreports`; nothing is sent. "Open GitHub Issue" opens a new issue;
attach the zip to it.

Without the app, open an issue at https://github.com/zexUlt/roost/issues with
the steps, what you expected and what happened, `roost --version` and the logs
(where they are: [README.md](README.md#logs)).
