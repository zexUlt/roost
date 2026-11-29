# The template of a native plugin of the Qt tier: a library on roost/plugin.hpp
# that is also the plugin of a QML module with a C++ type, and a QML panel.
# Build it against an installed SDK and the Qt of the roost you run:
#   cmake -S . -B build -DCMAKE_PREFIX_PATH="<sdk>;<Qt>"
cmake_minimum_required(VERSION 3.25)
project(plugin_native LANGUAGES CXX)

find_package(RoostSdk 0.1 REQUIRED)

# The id of the plugin: here and nowhere else. The manifest gets it from
# roost_add_plugin, the library is named after it, the panel gets it from the
# window, and the C++ sees it as ROOST_PLUGIN_ID.
set(PLUGIN_ID plugin-template-native)

# src/hello.hpp and src/hello.cpp are the C++ of the module (the type Hello);
# src/plugin.cpp is the rest of the library. One library is both what roost
# opens as native.library and what the QML engine loads for the module. The
# module URI must be unique among the plugins a roost loads: a second plugin
# with the same URI is refused.
roost_add_plugin(plugin_native ID ${PLUGIN_ID} VERSION 0.1.0
    SOURCES src/plugin.cpp
    QML_MODULE NativeTemplate
    QML_SOURCES src/hello.hpp src/hello.cpp)
# The generated registration code includes the headers of the types by name.
target_include_directories(plugin_native PRIVATE src)

# The panel of plugin.json.in, next to the plugin.json that roost_add_plugin
# writes. The install takes the whole plugin directory.
configure_file(qml/HelloPanel.qml
    ${CMAKE_CURRENT_BINARY_DIR}/${PLUGIN_ID}/qml/HelloPanel.qml COPYONLY)
