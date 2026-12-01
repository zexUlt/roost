[English version](README.en.md)

# Шаблон нативного плагина

Плагин с библиотекой на SDK (`roost/plugin.hpp`), QML-модулем с одним пустым C++-типом и одной панелью на QML. Библиотека — и `native.library` плагина, и плагин QML-модуля (уровень Qt, `docs/design/05-plugins.md`, «Нативные плагины»).

## Как сделать плагин

1. Скопируй каталог шаблона под любым именем: имя каталога ни на что не влияет. Шаблон лежит в `templates/plugin-native` дерева и в SDK: `<sdk>/share/roost-sdk/templates/plugin-native`.
2. В `CMakeLists.txt` смени `PLUGIN_ID`. Id задаётся только там: манифест, имя библиотеки, `ROOST_PLUGIN_ID` в C++ и свойство `pluginId` корня панели получают его от `roost_add_plugin` и окна. Допустимы строчные буквы, цифры, `-` и `_`, начинается с буквы; `keymap` зарезервирован.
3. Настрой и собери с SDK и Qt того же минора, что у `roost`, который запускаешь (Qt ставится отдельно; версию Qt своего `roost` показывает окно «О программе», строка «Qt …»; плагин с более новым минором `roostd` отвергает с сообщением про `native.qt`): `cmake -S . -B build "-DCMAKE_PREFIX_PATH=<sdk>;<Qt>"`, затем `cmake --build build`. Имя `<sdk>` — префикс установки SDK (каталог с `lib/cmake/RoostSdk`).
4. Установи плагин: `cmake --install build --prefix <каталог> --component roost-plugin`. Получится `<каталог>/roost-plugins/<id>`.
5. Положи этот каталог внутрь каталога, где `roostd` ищет плагины: `<каталог состояния>/plugins`. Каталог состояния — `$ROOST_CONFIG`, иначе `$XDG_CONFIG_HOME/roost`, иначе `~/.config/roost`.
6. Перезапусти `roostd`, затем окно. Проблемы загрузки видны в полосе проблем внизу окна и в stderr `roostd`. Панель ставится из контекстного меню любой панели: правая кнопка → Split with… → тип панели `<id>.hello`.
7. Правь `src/plugin.cpp` (`init` и `shutdown` на обёртке), `src/hello.hpp` (тип QML), `qml/HelloPanel.qml` и `plugin.json.in` (`name` — имя на странице Plugins окна настроек, панели, команды и прочее, что `roost_add_plugin` не пишет).

Имя QML-модуля (`NativeTemplate`; оно стоит в двух местах: `QML_MODULE` в `CMakeLists.txt` и `import` в `qml/HelloPanel.qml`; каталог модуля в установленном плагине называется так же) должно быть уникальным среди плагинов: второй плагин с тем же именем окно отказывается грузить. Смени его, если ставишь рядом несколько копий.

Подробности: `docs/design/05-plugins.md` (в дереве roost, на русском).
