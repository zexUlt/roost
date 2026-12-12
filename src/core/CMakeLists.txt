# What roost and roostd share. No GUI: QtCore, and QtNetwork for the socket.
add_library(roost_core STATIC
    appimage_environment.cpp
    appimage_install.cpp
    bus.cpp
    frame.cpp
    ghostty_result.cpp
    key_chord.cpp
    log_file.cpp
    log_handler.cpp
    log_sink.cpp
    login_shell.cpp
    plugin_path.cpp
    protocol.cpp
    pty.cpp
    rpc.cpp
    rpc_client.cpp
    shell_scrollback.cpp
    store.cpp
    symbol_keys.cpp
    terminal_theme.cpp
    theme_source.cpp
    update_verify.cpp
    version.cpp
    vt_key_encoder.cpp
    vt_mouse_encoder.cpp
    vt_render_state.cpp
    vt_terminal.cpp
)

target_include_directories(roost_core PUBLIC ${PROJECT_SOURCE_DIR}/src)
# On version.cpp only: the stamp of a beta changes on every CI run, and a
# define on the target would miss the compiler cache for every source of it.
set_source_files_properties(version.cpp PROPERTIES
    COMPILE_DEFINITIONS "ROOST_VERSION=\"${ROOST_VERSION_FULL}\"")
target_link_libraries(roost_core
    PUBLIC roost::compile_options Qt6::Core Qt6::Network
    PRIVATE ghostty-vt-static monocypher
)

# openpty() lives in libutil on Linux and in libc on macOS.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(roost_core PRIVATE util)
endif()

# The built-in themes, for the window and for roostd (src/core/theme_source.hpp).
qt_add_resources(roost_core roost_themes
    PREFIX /roost
    FILES themes/default.json
)
