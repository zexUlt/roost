# The manifest of a plugin: roostd reads it, and the window reads it to preload
# the plugins that ask for it (window.preload).
add_library(roost_manifest STATIC
    manifest.cpp
    manifest.hpp
)
# RoostSdk::sdk: manifest.cpp reads ROOST_SDK_VERSION_* from the header.
target_link_libraries(roost_manifest PUBLIC roost_core RoostSdk::sdk)

# Everything of roostd but main(), so that tests drive the real thing.
add_library(roostd_lib STATIC
    adapter_bridge.cpp
    backend.cpp
    backend_stderr.cpp
    bus_subscriptions.cpp
    dump.cpp
    keymap_service.cpp
    log_counts_service.cpp
    log_option.cpp
    plugin_directory_watcher.cpp
    plugins.cpp
    server.cpp
    session_channels.cpp
    shell_integration.cpp
    store_service.cpp
    terminal_colors_service.cpp
    waiting_since.cpp
    warm_pool.cpp
)

target_link_libraries(roostd_lib PUBLIC roost_manifest roost_core Qt6::Network)

qt_add_executable(roostd
    main.cpp
)

target_link_libraries(roostd PRIVATE roostd_lib)

set_target_properties(roostd PROPERTIES
    INSTALL_RPATH "${ROOST_INSTALL_RPATH}"
    INSTALL_RPATH_USE_LINK_PATH ${ROOST_INSTALL_RPATH_TO_QT}
)
install(TARGETS roostd RUNTIME DESTINATION ${ROOST_INSTALL_BINDIR} COMPONENT roost)

# The scripts that make a shell report its directory and prompt marks
# (shell_integration.hpp): next to bin/ in the build tree, where
# ShellIntegrationDirectory looks, and in the install layout.
file(GLOB_RECURSE _roost_shell_scripts
    RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}/shell-integration
    CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/shell-integration/*
    ${CMAKE_CURRENT_SOURCE_DIR}/shell-integration/.zshenv)
list(REMOVE_DUPLICATES _roost_shell_scripts)
foreach(_script ${_roost_shell_scripts})
    configure_file(shell-integration/${_script}
        ${PROJECT_BINARY_DIR}/shell-integration/${_script} COPYONLY)
endforeach()
install(DIRECTORY shell-integration/
    DESTINATION ${ROOST_INSTALL_SHELL_INTEGRATION_DIR} COMPONENT roost
    USE_SOURCE_PERMISSIONS)
