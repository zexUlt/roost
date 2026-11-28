# A native plugin of the Qt tier, as an author writes it outside the tree: a
# library on roost/plugin.hpp that is also the plugin of a QML module with a C++
# type, against an installed SDK and a Qt (tests/sdk/sdk_qt_tier_test.cpp builds
# and loads it).
cmake_minimum_required(VERSION 3.25)
project(native_qml LANGUAGES CXX)

# roost/plugin.hpp needs C++17; the author asks for it, as for any C++ project.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(RoostSdk 0.1 REQUIRED)

# counter.hpp and counter.cpp are the C++ of the module (the type Counter);
# Greeting.qml is its QML type, which the module carries in its resources;
# plugin.cpp and state.cpp are the rest of the library. The state is in the one
# image that both ends of the library see.
roost_add_plugin(native_qml ID native-qml VERSION 1.0.0
    SOURCES plugin.cpp state.cpp
    QML_MODULE NativeQml.Fixture
    QML_SOURCES counter.hpp counter.cpp
    QML_FILES Greeting.qml)

# The panel of the manifest, next to the plugin.json that roost_add_plugin wrote.
configure_file(qml/CounterPanel.qml
    ${CMAKE_CURRENT_BINARY_DIR}/native-qml/qml/CounterPanel.qml COPYONLY)

# The same library with another module URI, for the test that opens the library
# of one and loads the module of the other: two images of one plugin id, with
# a state each. It is not installed (the test copies it from the build). The
# module is another URI because a process takes a module's types once: Qt
# aborts on a second image of the same module.
roost_add_plugin(native_qml_split ID native-qml VERSION 1.0.0
    SOURCES plugin.cpp state.cpp
    OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/split
    NO_INSTALL
    QML_MODULE NativeQml.Split
    QML_SOURCES counter.hpp counter.cpp)

# Another plugin (another id) that ships the same module URI as native_qml: the
# window must refuse it, as Qt aborts on the second registration of a module.
# It is not installed (the test copies it from the build).
roost_add_plugin(native_qml_twin ID native-qml-twin VERSION 1.0.0
    SOURCES plugin.cpp state.cpp
    OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/twin
    NO_INSTALL
    QML_MODULE NativeQml.Fixture
    QML_SOURCES counter.hpp counter.cpp
    QML_FILES Greeting.qml)
configure_file(qml/CounterPanel.qml
    ${CMAKE_CURRENT_BINARY_DIR}/twin/qml/CounterPanel.qml COPYONLY)
