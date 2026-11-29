[English version](README.en.md)

# Пример: session-stats

Нативный плагин на SDK: библиотека на C++ считает сессии по состояниям, QML-панель показывает счётчики. В основную сборку пример не входит и собирается как сторонний плагин: только против установленного SDK и Qt (`tests/sdk/session_stats_sample_test.cpp` ставит SDK, собирает пример отдельно и грузит его настоящими `roostd` и окном).

## Что в нём

- `plugin.cpp` — библиотека на `roost/plugin.hpp`. В init она подписывается на `session.stateChanged` и `session.removed`, потом один раз зовёт `sessions.list`. События, пришедшие раньше ответа, новее ответа: `Stats::Seed` их сессий не трогает.
- `stats.hpp`, `stats.cpp` — счётчики по состояниям. Они статические внутри библиотеки: окно (`QLibrary`) и движок QML открывают один образ библиотеки, поэтому состояние одно на обоих.
- `session_stats.hpp`, `session_stats.cpp` — QML-тип `SessionStats` модуля `RoostSessionStats`: `counts` (число сессий каждого состояния) и `total`.
- `qml/StatsPanel.qml` — панель `session-stats.stats`; цвета только из `Roost.theme` (`tools/check_qml_colors.sh`).
- `plugin.json.in` — манифест без `id`, `version` и `native`: их пишет `roost_add_plugin`.

Всё работает в GUI-потоке: колбэки SDK и QML там же, замков нет.

## Как собрать

1. Распакуй SDK (`roost-sdk-<версия>.tar.gz` из релиза) и найди Qt 6.8 или новее.
2. `cmake -S samples/session-stats -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=<каталог SDK>;<каталог Qt>`
3. `cmake --build build`, затем `cmake --install build --prefix <каталог> --component roost-plugin`.
4. Положи `<каталог>/roost-plugins/session-stats` в каталог плагинов `roostd` (шаг 3 шаблона `templates/plugin-qml`), перезапусти `roostd` и окно, поставь панель `session-stats.stats` через Split with….

Модуль собирается в release против Qt, не новее Qt в roost (`docs/design/05-plugins.md`, «Нативные плагины»).
