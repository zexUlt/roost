[Русская версия](README.md)

# Sample: session-stats

A native plugin on the SDK: a C++ library counts the sessions by state, a QML panel shows the counters. The sample is not part of the main build and builds as a third-party plugin: against an installed SDK and Qt only (`tests/sdk/session_stats_sample_test.cpp` installs the SDK, builds the sample out of tree and loads it with the real `roostd` and window).

## What is in it

- `plugin.cpp`: the library on `roost/plugin.hpp`. In init it subscribes to `session.stateChanged` and `session.removed`, then calls `sessions.list` once. An event that comes before the answer is newer than the answer: `Stats::Seed` leaves its sessions alone.
- `stats.hpp`, `stats.cpp`: the counters by state. They are a static of the library: the window (`QLibrary`) and the QML engine open one image of the library, so the state is one for both.
- `session_stats.hpp`, `session_stats.cpp`: the QML type `SessionStats` of the module `RoostSessionStats`: `counts` (the number of sessions of each state) and `total`.
- `qml/StatsPanel.qml`: the panel `session-stats.stats`; colours come from `Roost.theme` only (`tools/check_qml_colors.sh`).
- `plugin.json.in`: the manifest without `id`, `version` and `native`: `roost_add_plugin` writes them.

Everything runs in the GUI thread: the SDK callbacks and QML are there, so there are no locks.

## Building

1. Unpack the SDK (`roost-sdk-<version>.tar.gz` of a release) and find Qt 6.8 or newer.
2. `cmake -S samples/session-stats -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=<SDK dir>;<Qt dir>`
3. `cmake --build build`, then `cmake --install build --prefix <dir> --component roost-plugin`.
4. Put `<dir>/roost-plugins/session-stats` into the plugins directory of `roostd` (step 3 of `templates/plugin-qml`), restart `roostd` and the window, and add the panel `session-stats.stats` with Split with….

Build the module in release against a Qt not newer than the Qt of roost (`docs/design/05-plugins.md`, "Нативные плагины").
