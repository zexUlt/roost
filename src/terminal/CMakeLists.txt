# The window side of a terminal: what owns one, who may touch it, and how it
# is drawn into the scene graph. The Qt Quick item that hosts the renderer is
# in src/qml_api.
add_library(roost_terminal STATIC
    io_thread.cpp
    keyboard_layout.hpp
    physical_keys.cpp
    qt_key_mapping.cpp
    renderer.cpp
    session_pane.cpp
    terminal_session.cpp
    warm_terminals.cpp
)

target_link_libraries(roost_terminal PUBLIC roost_core Qt6::Quick)

# The keyboard layout of the OS (keyboard_layout.hpp), one file per platform.
# macOS: Objective-C++ with ARC over Text Input Sources (Carbon's HIToolbox)
# and the distributed notification center (Foundation). Linux: XKB of the X
# server through xkbcommon-x11 (Debian and Ubuntu: libxkbcommon-x11-dev, which
# brings libxkbcommon-dev and libxcb-xkb-dev): xkbcommon-x11 reads the keymap
# and the group from the server, xcb/xkb.h describes the XKB events.
if(APPLE)
    target_sources(roost_terminal PRIVATE keyboard_layout_macos.mm)
    set_source_files_properties(keyboard_layout_macos.mm PROPERTIES
        COMPILE_OPTIONS -fobjc-arc)
    target_link_libraries(roost_terminal PRIVATE
        "-framework Carbon" "-framework Foundation")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(roost_terminal PRIVATE keyboard_layout_linux.cpp)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(ROOST_XKB REQUIRED IMPORTED_TARGET
        xkbcommon xkbcommon-x11 xcb-xkb)
    target_link_libraries(roost_terminal PRIVATE PkgConfig::ROOST_XKB)
else()
    target_sources(roost_terminal PRIVATE keyboard_layout_unsupported.cpp)
endif()
