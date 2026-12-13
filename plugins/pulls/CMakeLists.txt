# The pulls plugin: the pull requests of a session. build/<preset>/roost-plugins/pulls
# holds plugin.json, backend/pulls-backend and the QML module RoostPulls in
# qml/RoostPulls/ (the button and the popup of the list), which the manifest key
# native.qmlImportPath makes the window put on the import path; the terminal
# plugin and the chat show the button, the marks of the sessions list are its own QML.
set(ROOST_PULLS_PLUGIN_DIR ${ROOST_PLUGINS_OUTPUT_DIR}/pulls)

# Everything of the backend but main(), so that tests drive the real thing.
add_library(pulls_backend_lib STATIC
    backend/program_run.cpp
    backend/pull_info.cpp
    backend/pulls.cpp
)
target_include_directories(pulls_backend_lib PUBLIC ${PROJECT_SOURCE_DIR}/plugins)
target_link_libraries(pulls_backend_lib PUBLIC roost_plugin_backend)

qt_add_executable(pulls-backend backend/main.cpp)
target_link_libraries(pulls-backend PRIVATE pulls_backend_lib Qt6::Core)
set_target_properties(pulls-backend PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${ROOST_PULLS_PLUGIN_DIR}/backend)

configure_file(plugin.json ${ROOST_PULLS_PLUGIN_DIR}/plugin.json COPYONLY)
# A module of plain QML: its files are copied, no library.
foreach(file qmldir PullsButton.qml PullsPopup.qml PullsFeed.qml)
    configure_file(qml/RoostPulls/${file}
        ${ROOST_PULLS_PLUGIN_DIR}/qml/RoostPulls/${file} COPYONLY)
endforeach()

install(FILES plugin.json DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/pulls
    COMPONENT roost)
install(FILES qml/RoostPulls/qmldir qml/RoostPulls/PullsPopup.qml
    qml/RoostPulls/PullsFeed.qml qml/RoostPulls/PullsButton.qml
    DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/pulls/qml/RoostPulls
    COMPONENT roost)
roost_install_plugin_binary(pulls pulls-backend backend)
