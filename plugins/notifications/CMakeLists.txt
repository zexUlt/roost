# The notifications plugin (M8): a backend that runs the user's commands when a
# session needs a human, is done or failed. build/<preset>/roost-plugins/
# notifications holds plugin.json, backend/notifications-backend and the native
# library lib/libnotifications (window/plugin.cpp: the notifications of the
# desktop of the window), which the window loads.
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

# The window's side of the plugin (window/): the controller over the SDK and the
# notifier of the platform behind DesktopNotifier. Libraries of their own, so
# that the tests drive the real classes without the module: the controller
# needs Qt Core and the SDK only, the notifier of D-Bus (Linux; built wherever
# Qt6::DBus is found, a development machine too) QtDBus, the one of macOS
# UserNotifications. Position independent: the module links them.
add_library(notifications_window_lib STATIC
    window/desktop_notifier.hpp
    window/notification_ids.cpp
    window/notification_ids.hpp
    window/window_notifications.cpp
    window/window_notifications.hpp
)
target_include_directories(notifications_window_lib PUBLIC ${PROJECT_SOURCE_DIR}/plugins)
target_link_libraries(notifications_window_lib PUBLIC RoostSdk::sdk Qt6::Core)
set_target_properties(notifications_window_lib PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(TARGET Qt6::DBus)
    add_library(notifications_notifier_linux STATIC
        window/desktop_notifier_linux.cpp
        window/desktop_notifier_linux.hpp
        window/desktop_notifier_make_linux.cpp
    )
    target_link_libraries(notifications_notifier_linux PUBLIC
        notifications_window_lib Qt6::DBus)
    set_target_properties(notifications_notifier_linux PROPERTIES
        POSITION_INDEPENDENT_CODE ON)
endif()
# The macOS one: Objective-C++ over UserNotifications, with ARC wherever it is
# compiled (the module has its own copy of it).
set_source_files_properties(window/desktop_notifier_macos.mm PROPERTIES
    COMPILE_OPTIONS -fobjc-arc)
if(APPLE)
    add_library(notifications_notifier_macos STATIC
        window/desktop_notifier_macos.hpp
        window/desktop_notifier_macos.mm
        window/desktop_notifier_make_macos.cpp
    )
    target_link_libraries(notifications_notifier_macos PUBLIC
        notifications_window_lib "-framework Foundation" "-framework UserNotifications")
    set_target_properties(notifications_notifier_macos PROPERTIES
        POSITION_INDEPENDENT_CODE ON)
elseif(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(notifications_window_lib PRIVATE window/desktop_notifier_none.cpp)
endif()

# The native library, built through the SDK as a third-party plugin is, and laid
# out next to backend/ and qml/. plugin.json is made from plugin.json.in with
# the id, the version and native {library, sdk, qt}. NO_INSTALL: the install()
# of roost_add_plugin would put the whole directory, library included, into
# Resources on macOS, where code does not belong (codesign), and the manifest
# would be installed twice; the files below and roost_install_plugin_binary
# (cmake/Install.cmake) lay it out for the OS.
set(ROOST_NOTIFICATIONS_QT_COMPONENTS Core)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND ROOST_NOTIFICATIONS_QT_COMPONENTS DBus)
endif()
roost_add_plugin(notifications_library ID notifications VERSION 0.1.0
    SOURCES window/plugin.cpp
    OUTPUT_DIRECTORY ${ROOST_NOTIFICATIONS_PLUGIN_DIR}
    QT_COMPONENTS ${ROOST_NOTIFICATIONS_QT_COMPONENTS}
    NO_INSTALL)
# The module is made of the same sources as the libraries above, compiled for
# it: the runtime of UBSan is linked into executables only, so a module with its
# checks has an undefined __ubsan_handle_* and does not load (the sanitizer
# preset), and the code that goes into the module is built without them, as the
# fixtures of tests/sdk_host are. The libraries of the tests stay as they are,
# with the checks. ASan has no such limit.
target_compile_options(notifications_library PRIVATE -fno-sanitize=undefined)
target_include_directories(notifications_library PRIVATE ${PROJECT_SOURCE_DIR}/plugins)
target_sources(notifications_library PRIVATE
    window/desktop_notifier.hpp
    window/notification_ids.cpp
    window/notification_ids.hpp
    window/window_notifications.cpp
    window/window_notifications.hpp
)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(notifications_library PRIVATE
        window/desktop_notifier_linux.cpp
        window/desktop_notifier_linux.hpp
        window/desktop_notifier_make_linux.cpp
    )
elseif(APPLE)
    target_sources(notifications_library PRIVATE
        window/desktop_notifier_macos.hpp
        window/desktop_notifier_macos.mm
        window/desktop_notifier_make_macos.cpp
    )
    target_link_libraries(notifications_library PRIVATE
        "-framework Foundation" "-framework UserNotifications")
else()
    target_sources(notifications_library PRIVATE window/desktop_notifier_none.cpp)
endif()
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
