# The keep-awake plugin (M8): a backend that holds the computer awake while a
# session works. build/<preset>/roost-plugins/keepawake holds plugin.json,
# backend/keepawake-backend and the QML of the settings page and of the mark in
# the status bar.
set(ROOST_KEEPAWAKE_PLUGIN_DIR ${ROOST_PLUGINS_OUTPUT_DIR}/keepawake)

# Everything of the backend but main(), so that tests drive the real thing.
add_library(keepawake_backend_lib STATIC backend/keep_awake.cpp)
target_include_directories(keepawake_backend_lib PUBLIC ${PROJECT_SOURCE_DIR}/plugins)
target_link_libraries(keepawake_backend_lib PUBLIC roost_plugin_backend)

qt_add_executable(keepawake-backend backend/main.cpp)
target_link_libraries(keepawake-backend PRIVATE keepawake_backend_lib Qt6::Core)
set_target_properties(keepawake-backend PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${ROOST_KEEPAWAKE_PLUGIN_DIR}/backend)

configure_file(plugin.json ${ROOST_KEEPAWAKE_PLUGIN_DIR}/plugin.json COPYONLY)
foreach(file KeepAwakeSettings.qml KeepAwakeStatus.qml)
    configure_file(qml/${file} ${ROOST_KEEPAWAKE_PLUGIN_DIR}/qml/${file} COPYONLY)
endforeach()

install(FILES plugin.json DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/keepawake
    COMPONENT roost)
install(FILES qml/KeepAwakeSettings.qml qml/KeepAwakeStatus.qml
    DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/keepawake/qml COMPONENT roost)
roost_install_plugin_binary(keepawake keepawake-backend backend)
