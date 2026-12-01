[Русская версия](README.md)

# Native plugin template

A plugin with a library on the SDK (`roost/plugin.hpp`), a QML module with one empty C++ type and one QML panel. The library is both the `native.library` of the plugin and the plugin of the QML module (the Qt tier, `docs/design/05-plugins.md`, "Нативные плагины").

## Making a plugin

1. Copy the template directory under any name: the directory name does not matter. The template is in the tree as `templates/plugin-native` and in the SDK as `<sdk>/share/roost-sdk/templates/plugin-native`.
2. Change `PLUGIN_ID` in `CMakeLists.txt`. The id is set only there: the manifest, the library name, `ROOST_PLUGIN_ID` in C++ and the `pluginId` property of the panel's root get it from `roost_add_plugin` and from the window. Allowed are lowercase letters, digits, `-` and `_`, starting with a letter; `keymap` is reserved.
3. Configure and build against the SDK and a Qt of the same minor as the `roost` you run (the Qt is installed separately; the version in your `roost` is on the line "Qt ..." of the About window, and `roostd` refuses a plugin with a newer minor, with a message about `native.qt`): `cmake -S . -B build "-DCMAKE_PREFIX_PATH=<sdk>;<Qt>"`, then `cmake --build build`. `<sdk>` is the install prefix of the SDK (the directory with `lib/cmake/RoostSdk`).
4. Install the plugin: `cmake --install build --prefix <dir> --component roost-plugin`. The result is `<dir>/roost-plugins/<id>`.
5. Put that directory into the directory where `roostd` looks for plugins: `<state directory>/plugins`. The state directory is `$ROOST_CONFIG`, otherwise `$XDG_CONFIG_HOME/roost`, otherwise `~/.config/roost`.
6. Restart `roostd`, then the window. Load problems show up in the problems bar at the bottom of the window and on the stderr of `roostd`. Put the panel into the window from the context menu of any panel: right-click → Split with… → the panel type `<id>.hello`.
7. Edit `src/plugin.cpp` (`init` and `shutdown` on the wrapper), `src/hello.hpp` (the QML type), `qml/HelloPanel.qml` and `plugin.json.in` (the `name` shown on the Plugins page of the settings, panels, commands and whatever `roost_add_plugin` does not write).

The name of the QML module (`NativeTemplate`; it stands in two places: `QML_MODULE` in `CMakeLists.txt` and the `import` in `qml/HelloPanel.qml`; the module directory of the installed plugin is named after it) must be unique among plugins: the window refuses to load a second plugin with the same name. Change it if you install several copies side by side.

Details: `docs/design/05-plugins.md` in the roost tree (in Russian).
