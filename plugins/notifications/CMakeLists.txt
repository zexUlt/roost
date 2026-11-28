# The notifications plugin (M8): a backend that runs the user's commands when a
# session needs a human, is done or failed. build/<preset>/roost-plugins/
# notifications holds plugin.json, backend/notifications-backend and the native
# library lib/libnotifications (window/plugin.cpp), which the window loads.
set(ROOST_NOTIFICATIONS_PLUGIN_DIR ${ROOST_PLUGINS_OUTPUT_DIR}/notifications)

# Everything of the backend but main(), so that tests drive the real thing.
add_library(notifications_backend_lib STATIC
    backend/command_runner.cpp
    backend/diagnostics.cpp
    backend/notifier.cpp
    backend/settings.cpp
)
target_include_directories(notifications_backend_lib PUBLIC ${PROJECT_SOURCE_DIR}/plugins)
target_link_libraries(notifications_backend_lib PUBLIC roost_plugin_backend)

qt_add_executable(notifications-backend backend/main.cpp)
target_link_libraries(notifications-backend PRIVATE notifications_backend_lib Qt6::Core)
set_target_properties(notifications-backend PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${ROOST_NOTIFICATIONS_PLUGIN_DIR}/backend)

# The native library, built through the SDK as a third-party plugin is, and laid
# out next to backend/ and qml/. plugin.json is made from plugin.json.in with
# the id, the version and native {library, sdk, qt}. NO_INSTALL: the install()
# of roost_add_plugin would put the whole directory, library included, into
# Resources on macOS, where code does not belong (codesign), and the manifest
# would be installed twice; the files below and roost_install_plugin_binary
# (cmake/Install.cmake) lay it out for the OS.
roost_add_plugin(notifications_library ID notifications VERSION 0.1.0
    SOURCES window/plugin.cpp
    OUTPUT_DIRECTORY ${ROOST_NOTIFICATIONS_PLUGIN_DIR}
    QT_COMPONENTS Core
    NO_INSTALL)
# The settings page of the plugin (contributes.settings): plain QML, read by
# the window from the directory of the plugin.
configure_file(qml/NotificationsSettings.qml
    ${ROOST_NOTIFICATIONS_PLUGIN_DIR}/qml/NotificationsSettings.qml COPYONLY)

install(FILES ${ROOST_NOTIFICATIONS_PLUGIN_DIR}/plugin.json
    DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/notifications COMPONENT roost)
install(FILES qml/NotificationsSettings.qml
    DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/notifications/qml COMPONENT roost)
roost_install_plugin_binary(notifications notifications-backend backend)
roost_install_plugin_binary(notifications notifications_library lib)
