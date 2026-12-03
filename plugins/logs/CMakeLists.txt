# The log of roost and roostd (docs/design/06-panels.md): build/<preset>/roost-plugins/logs
# holds plugin.json and the QML module RoostLogs in qml/RoostLogs/ (qmldir, the
# library, the types), which the manifest key native.qmlImportPath makes the
# window put on the import path. No backend: the window reads the log files
# itself, and `window.preload` loads the plugin without roostd. qml/ holds the
# panel (LogPanel.qml) and the status item (LogStatus.qml) that the manifest
# contributes, over the reader and the model of this directory.
set(ROOST_LOGS_PLUGIN_DIR ${ROOST_PLUGINS_OUTPUT_DIR}/logs)

configure_file(plugin.json ${ROOST_LOGS_PLUGIN_DIR}/plugin.json COPYONLY)
configure_file(qml/LogPanel.qml
    ${ROOST_LOGS_PLUGIN_DIR}/qml/LogPanel.qml COPYONLY)
configure_file(qml/LogStatus.qml
    ${ROOST_LOGS_PLUGIN_DIR}/qml/LogStatus.qml COPYONLY)

# The reader of the files and the model over Qt Core, so that tests drive the
# real thing without a QML engine. Position independent: the QML module links
# it.
add_library(logs_lib STATIC
    model/log_line.cpp
    reader/log_reader.cpp
    qml_types/log_model.cpp
)
target_include_directories(logs_lib PUBLIC ${PROJECT_SOURCE_DIR}/plugins)
target_link_libraries(logs_lib PUBLIC Qt6::Core)
set_target_properties(logs_lib PROPERTIES POSITION_INDEPENDENT_CODE ON)
# The module registers LogModel through QML_FOREIGN, so qmltyperegistrar needs
# the meta types of the library.
qt_extract_metatypes(logs_lib)

# The QML module RoostLogs: a shared plugin the engine loads from the plugin's
# own directory. NO_CACHEGEN, as the modules of roost (src/roost).
qt_add_plugin(logs_qml CLASS_NAME RoostLogsPlugin)
qt_add_qml_module(logs_qml
    PLUGIN_TARGET logs_qml
    URI RoostLogs
    VERSION 1.0
    OUTPUT_DIRECTORY ${ROOST_LOGS_PLUGIN_DIR}/qml/RoostLogs
    SOURCES
        module/log_model_foreign.cpp
        module/log_model_foreign.hpp
    NO_CACHEGEN
)
target_include_directories(logs_qml PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/module)
target_link_libraries(logs_qml PRIVATE logs_lib Qt6::Qml)

# What the build tree holds, minus the .qrc that is a build artefact: the
# manifest, the panel and the item, qmldir and qmltypes of the module, and its
# library.
install(FILES plugin.json DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/logs
    COMPONENT roost)
install(FILES qml/LogPanel.qml qml/LogStatus.qml
    DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/logs/qml COMPONENT roost)
install(FILES
    ${ROOST_LOGS_PLUGIN_DIR}/qml/RoostLogs/qmldir
    ${ROOST_LOGS_PLUGIN_DIR}/qml/RoostLogs/logs_qml.qmltypes
    DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/logs/qml/RoostLogs
    COMPONENT roost)
roost_install_plugin_binary(logs logs_qml qml/RoostLogs)
