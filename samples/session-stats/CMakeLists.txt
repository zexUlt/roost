# A native plugin of the Qt tier on the SDK, as an author writes it outside the
# tree: a library on roost/plugin.hpp that keeps the counters of the sessions and
# is also the plugin of the QML module RoostSessionStats, whose type SessionStats
# the panel shows them with. It builds against an installed SDK and a Qt only
# (README.md).
cmake_minimum_required(VERSION 3.25)
project(session_stats LANGUAGES CXX)

find_package(RoostSdk 0.1 REQUIRED)

# stats.* and plugin.cpp are the library (the counters and the host calls);
# session_stats.* is the C++ of the module (the type SessionStats). The counters
# are in the one image of the library that both ends see.
roost_add_plugin(session_stats ID session-stats VERSION 0.1.0
    SOURCES plugin.cpp stats.cpp
    QML_MODULE RoostSessionStats
    QML_SOURCES session_stats.hpp session_stats.cpp)

# The panel of the manifest, next to the plugin.json that roost_add_plugin wrote.
configure_file(qml/StatsPanel.qml
    ${CMAKE_CURRENT_BINARY_DIR}/session-stats/qml/StatsPanel.qml COPYONLY)
