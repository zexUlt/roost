[Русская версия](README.md)

# Sample: session-stats

A native plugin on the SDK: a C++ library counts the sessions by state, a QML panel shows the counters. The sample is not part of the main build and builds as a third-party plugin: against an installed SDK and Qt only (`tests/sdk/session_stats_sample_test.cpp` installs the SDK, builds the sample out of tree and loads it with the real `roostd` and window).

## What is in it

- `plugin.cpp`: the library on `roost/plugin.hpp`. In init it subscribes to `session.stateChanged`, `session.removed`, `session.adapterStarted` and `window.changed`, then calls `sessions.list`. The list is read again after `session.adapterStarted` (an adapter changes sessions with no events while it is down) and after the connection to `roostd` is back (`window.changed` with `connected: true`: the window renews the subscriptions itself, but the events of the break are lost). A list with no answer, or with a non-empty `unavailable`, is asked again after a pause of 0.5 s that doubles after each such answer, up to 30 s, as the window does (`SessionService`); the `QTimer` is stopped in `shutdown`.
- `stats.hpp`, `stats.cpp`: the counters by state and the order of the news. An event and the answer of a list are compared by a sequence number, not by when they arrived: an event that came after the request was sent is newer than its answer, one before the request is older. It holds for every list, not only the first; the numbers of the events are kept while a list is out. An answer that comes after a newer one is not applied. The counters are a static of the library: the window (`QLibrary`) and the QML engine open one image of the library, so the state is one for both.
- `session_stats.hpp`, `session_stats.cpp`: the QML type `SessionStats` of the module `RoostSessionStats`: `counts` (the number of sessions of each state), `total`, `loaded` (a list is answered) and `unavailable` (the agents whose adapter gave no list: their sessions are not counted).
- `qml/StatsPanel.qml`: the panel `session-stats.stats`; colours come from `Roost.theme` only (`tools/check_qml_colors.sh`).
- `plugin.json.in`: the manifest without `id`, `version` and `native`: `roost_add_plugin` writes them.

Until the first answer the panel says `Sessions: unknown`, and so it does when the connection to `roostd` is lost (as the window, which empties its cache then); the agents with no answer are named in a line `Not counted, no answer: …`: their sessions are not counted as zero silently. `shutdown` resets the counters, so the QML objects that outlive an unload or a reload of the plugin show `unknown`, not frozen numbers.

What the sample does not do: it does not tell an agent with no answer from an agent with no sessions beyond the list `unavailable`, and it does not show the earlier sessions of an agent while it is silent; it does not show the reason from `unavailable`; the events lost in a break of the connection it recovers only by reading the list again. Everything runs in the GUI thread: the SDK callbacks, QML and the timer are there, so there are no locks.

## Building

1. Unpack the SDK (`roost-sdk-<version>.tar.gz` of a release) and find Qt 6.8 or newer.
2. `cmake -S samples/session-stats -B build -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=<SDK dir>;<Qt dir>"`
3. `cmake --build build`, then `cmake --install build --prefix <dir> --component roost-plugin`.
4. Put `<dir>/roost-plugins/session-stats` into the plugins directory of `roostd` (step 3 of `templates/plugin-qml`), restart `roostd` and the window, and add the panel `session-stats.stats` with Split with….

Build the module in release against a Qt not newer than the Qt of roost (`docs/design/05-plugins.md`, "Нативные плагины").
