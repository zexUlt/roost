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
    store_service.cpp
    terminal_colors_service.cpp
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
