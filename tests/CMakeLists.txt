find_package(Qt6 REQUIRED COMPONENTS Test)

# Tests never touch the real ~/.config/roost or another program's config, and
# leave no QML disk cache behind in the user's cache directory.
set(ROOST_TEST_ENVIRONMENT
    QT_QPA_PLATFORM=offscreen
    QML_DISABLE_DISK_CACHE=1
    ROOST_TEST_UPDATES_URL=
)

# ctest runs the tests in parallel (execution.jobs in CMakePresets.json). Each
# test uses a temporary directory and a socket path of its own, so none
# needs a lock today. A test that must share a path, a port or a lock file with
# another gets RESOURCE_LOCK with a comment on what it shares; RUN_SERIAL is for
# timing checks only (frame_budget_test).

# Ties a child of a test to the test process; apart, so that the tests that start
# roostd without a window need no more than Qt Core.
add_library(roost_test_lifeline STATIC helpers/process_lifeline.cpp)
target_include_directories(roost_test_lifeline PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(roost_test_lifeline PUBLIC roost::compile_options Qt6::Core)

# Shared by several tests.
add_library(roost_test_helpers STATIC
    helpers/detached_daemons.cpp
    helpers/loaded_images.cpp
    helpers/program_run.cpp
    helpers/refusing_server.cpp
    helpers/roostd_process.cpp
    helpers/scoped_env.cpp
    helpers/thread_cpu.cpp
    helpers/window_teardown.cpp
)
target_include_directories(roost_test_helpers PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(roost_test_helpers PUBLIC
    roost::compile_options roost_core roost_test_lifeline Qt6::Core Qt6::Gui
    Qt6::Test)

# Helpers for the tests of terminal channels; apart, so the others do not link
# roost_terminal.
add_library(roost_test_terminal_helpers STATIC
    helpers/channels_left.cpp
    helpers/counting_proxy.cpp
)
target_link_libraries(roost_test_terminal_helpers PUBLIC
    roost_test_helpers roost_terminal)

# The server of the loopback that answers the check for a newer release, for the
# tests of the updates.
add_library(roost_test_release_server STATIC helpers/release_server.cpp)
target_link_libraries(roost_test_release_server PUBLIC
    roost_test_helpers Qt6::Network)

# The check of the geometry of a window over its Qt Quick items.
add_library(roost_test_layout_check STATIC helpers/layout_check.cpp)
target_link_libraries(roost_test_layout_check PUBLIC
    roost_test_helpers Qt6::Quick)

# The window of the shell with the sessions panel, for the tests of that panel.
add_library(roost_test_sessions_window STATIC helpers/sessions_window.cpp)
target_link_libraries(roost_test_sessions_window PUBLIC
    roost_test_helpers roost_app roost_shell roost_qml_api roost_api
    notifications_window_lib Qt6::Qml Qt6::Quick)
target_compile_definitions(roost_test_sessions_window PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")

# A key-down of AppKit and the decision of the shell's MenuKeyFilter on it:
# Objective-C++ with ARC, as the AppKit side of the shell.
if(APPLE)
    add_library(roost_test_key_down STATIC helpers/key_down_macos.mm)
    set_source_files_properties(helpers/key_down_macos.mm PROPERTIES
        COMPILE_OPTIONS -fobjc-arc)
    target_link_libraries(roost_test_key_down PUBLIC
        roost_test_helpers roost_shell "-framework AppKit")
endif()

# One executable per test file, so a crash in one does not hide the others.
function(roost_add_qt_test name source)
    # test_environment.cpp is a source, not a library member: the linker may drop
    # an unreferenced object of a static library.
    qt_add_executable(${name} ${source}
        ${CMAKE_CURRENT_SOURCE_DIR}/helpers/test_environment.cpp)
    target_link_libraries(${name} PRIVATE roost_core Qt6::Test ${ARGN})
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES ENVIRONMENT "${ROOST_TEST_ENVIRONMENT}")
endfunction()

roost_add_qt_test(ghostty_formatter_test core/ghostty_formatter_test.cpp ghostty-vt-static)
roost_add_qt_test(bus_test core/bus_test.cpp)
roost_add_qt_test(test_environment_test core/test_environment_test.cpp Qt6::Gui)
# The same binary with the variables removed: the guard alone must set them.
add_test(NAME test_environment_unset
    COMMAND ${CMAKE_COMMAND} -E env --unset=QT_QPA_PLATFORM --unset=QML_DISABLE_DISK_CACHE --unset=ROOST_TEST_UPDATES_URL --unset=ROOST_CLAUDE_JOBS_DIR --unset=ROOST_CLAUDE_MANAGED_SETTINGS --unset=ROOST_DATA
        $<TARGET_FILE:test_environment_test>)
roost_add_qt_test(frame_test core/frame_test.cpp)
# The check of a downloaded release against files made by the real minisign.
roost_add_qt_test(update_verify_test core/update_verify_test.cpp)
target_compile_definitions(update_verify_test PRIVATE
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
# Replacing the running AppImage: POSIX file operations in temp directories.
roost_add_qt_test(appimage_install_test core/appimage_install_test.cpp)
# The environment of what an AppImage starts: pure functions.
roost_add_qt_test(appimage_environment_test core/appimage_environment_test.cpp)
roost_add_qt_test(rpc_test core/rpc_test.cpp)
roost_add_qt_test(rpc_value_text_test core/rpc_value_text_test.cpp)
roost_add_qt_test(rpc_client_peer_pid_test core/rpc_client_peer_pid_test.cpp
    roost_test_helpers)
roost_add_qt_test(key_chord_test core/key_chord_test.cpp)
roost_add_qt_test(plugin_path_test core/plugin_path_test.cpp)
roost_add_qt_test(store_test core/store_test.cpp roost_test_helpers)
# The log line from Qt's message pattern, the file sink and the counter; real
# files in temporary directories, child processes of the test itself that append
# to one file. The writers are processes, so no thread label.
roost_add_qt_test(log_sink_test core/log_sink_test.cpp roost_test_helpers)
# The handler of roostd's log (core/log_handler.hpp): real files, threads that
# log at once, std threads only.
roost_add_qt_test(log_handler_test core/log_handler_test.cpp)
set_tests_properties(log_handler_test PROPERTIES LABELS "threads;threads_std")
roost_add_qt_test(vt_terminal_test core/vt_terminal_test.cpp)
roost_add_qt_test(shell_scrollback_test core/shell_scrollback_test.cpp)
roost_add_qt_test(vt_render_state_test core/vt_render_state_test.cpp)
roost_add_qt_test(vt_colors_test core/vt_colors_test.cpp)
roost_add_qt_test(vt_key_encoder_test core/vt_key_encoder_test.cpp)
roost_add_qt_test(vt_mouse_encoder_test core/vt_mouse_encoder_test.cpp)
roost_add_qt_test(terminal_session_test terminal/terminal_session_test.cpp roost_terminal)
roost_add_qt_test(renderer_runs_test terminal/renderer_runs_test.cpp roost_terminal)
roost_add_qt_test(qt_key_mapping_test terminal/qt_key_mapping_test.cpp roost_terminal)
roost_add_qt_test(physical_keys_test terminal/physical_keys_test.cpp roost_terminal)
# The keyboard layout of the host's OS: the query and the watch run for real.
roost_add_qt_test(keyboard_layout_test terminal/keyboard_layout_test.cpp roost_terminal)
roost_add_qt_test(qt_key_layout_test terminal/qt_key_layout_test.cpp roost_terminal)
roost_add_qt_test(default_font_test terminal/default_font_test.cpp roost_terminal)
roost_add_qt_test(terminal_item_test qml_api/terminal_item_test.cpp roost_qml_api)
roost_add_qt_test(terminal_item_input_test qml_api/terminal_item_input_test.cpp roost_qml_api)
roost_add_qt_test(terminal_item_paste_test qml_api/terminal_item_paste_test.cpp roost_qml_api)
roost_add_qt_test(terminal_item_layout_test qml_api/terminal_item_layout_test.cpp roost_qml_api)
roost_add_qt_test(terminal_item_remainder_test qml_api/terminal_item_remainder_test.cpp roost_qml_api)
roost_add_qt_test(roost_binding_key_test qml_api/roost_binding_key_test.cpp
    roost_qml_api roost_qml_apiplugin Qt6::Qml)
roost_add_qt_test(roost_agent_commands_test qml_api/roost_agent_commands_test.cpp
    roost_qml_api roost_qml_apiplugin Qt6::Qml)
roost_add_qt_test(terminal_item_mouse_test qml_api/terminal_item_mouse_test.cpp roost_qml_api)
roost_add_qt_test(terminal_item_selection_test qml_api/terminal_item_selection_test.cpp roost_qml_api)
roost_add_qt_test(terminal_item_link_test qml_api/terminal_item_link_test.cpp roost_qml_api)
roost_add_qt_test(terminal_paint_node_test qml_api/terminal_paint_node_test.cpp
    roost_qml_api roost_test_helpers Qt6::Quick)
set_tests_properties(terminal_paint_node_test PROPERTIES
    ENVIRONMENT "${ROOST_TEST_ENVIRONMENT};QSG_RENDER_LOOP=basic")
add_test(NAME terminal_paint_node_test_threaded COMMAND terminal_paint_node_test)
set_tests_properties(terminal_paint_node_test_threaded PROPERTIES
    ENVIRONMENT "${ROOST_TEST_ENVIRONMENT};QSG_RENDER_LOOP=threaded"
    LABELS threads)
# The structure of the scene graph, read from the notifications it sends to its
# renderer: needs Qt6::QuickPrivate, so it is built only where that exists. Qt's
# QuickPrivate depends on GuiPrivate, which needs the Vulkan headers and XKB;
# the Linux CI images do not have them, so the test does not run there (it runs
# on macOS).
if(TARGET Qt6::QuickPrivate)
    roost_add_qt_test(terminal_grid_tree_test qml_api/terminal_grid_tree_test.cpp
        roost_qml_api Qt6::Quick Qt6::QuickPrivate)
    set_tests_properties(terminal_grid_tree_test PROPERTIES
        ENVIRONMENT "${ROOST_TEST_ENVIRONMENT};QSG_RENDER_LOOP=basic"
        LABELS threads)
endif()

# The frame benchmark (design.md section 9): ten sessions fed 1 MB/s each by one
# writer, the GUI thread's time per frame measured apart from rendering. Offscreen has no
# RHI, so Qt Quick draws in software, whose render thread exists only with
# QSG_RENDER_LOOP=threaded (prior-art section 5.1).
roost_add_qt_test(frame_budget_test bench/frame_budget_test.cpp roost_qml_api
    roost_test_helpers)
set_tests_properties(frame_budget_test PROPERTIES
    ENVIRONMENT "${ROOST_TEST_ENVIRONMENT};QSG_RENDER_LOOP=threaded"
    TIMEOUT 120
    # The budget is a timing check: never beside other tests under ctest -j.
    RUN_SERIAL TRUE
)

# The benchmark that fixes the encoding of SDK 0.x: the GUI thread's CPU time
# per round trip of host->call (a plugin on the C++ wrapper, loaded as roost
# loads one) against Roost.call from QML. The plugin is laid out as
# roost_add_plugin does, under the binary directory of this one; the manifest
# is the one of the fixtures of tests/sdk_host. A timing: never beside other
# tests under ctest -j. It prints the numbers and asserts nothing unless
# ROOST_SDK_BENCH=check (a release build on a quiet machine).
find_package(Threads REQUIRED)
roost_add_plugin(sdk_bench_plugin ID sdk_bench VERSION 0.1.0
    SOURCES bench/sdk_call_bench_plugin.cpp helpers/thread_cpu.cpp
    MANIFEST ${CMAKE_CURRENT_SOURCE_DIR}/sdk_host/fixtures/plugin.json.in
    OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/sdk_bench_plugin
    QT_COMPONENTS Core
    NO_INSTALL)
target_include_directories(sdk_bench_plugin PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(sdk_bench_plugin PRIVATE roost::compile_options
    Threads::Threads)
target_compile_options(sdk_bench_plugin PRIVATE -Werror)
roost_enable_ubsan_in_module(sdk_bench_plugin)
roost_add_qt_test(sdk_call_bench_test bench/sdk_call_bench_test.cpp
    roost_sdk_host roost_qml_api roost_qml_apiplugin roost_test_helpers Qt6::Qml)
target_compile_definitions(sdk_call_bench_test PRIVATE
    SDK_BENCH_PLUGIN_DIR="${CMAKE_CURRENT_BINARY_DIR}/sdk_bench_plugin")
add_dependencies(sdk_call_bench_test sdk_bench_plugin)
set_tests_properties(sdk_call_bench_test PROPERTIES
    ENVIRONMENT "${ROOST_TEST_ENVIRONMENT}"
    TIMEOUT 300
    RUN_SERIAL TRUE
)

# A roostd of another version as a process, with the socket lock of roostd, for
# daemon_restart_test.
add_executable(refusing_daemon helpers/refusing_daemon.cpp)
target_link_libraries(refusing_daemon PRIVATE roost_test_helpers)

# A TUI that draws, asks its terminal questions and counts the answers.
add_executable(fake_tui helpers/fake_tui.cpp)
target_link_libraries(fake_tui PRIVATE roost::compile_options)

roost_add_qt_test(pty_test core/pty_test.cpp roost_test_helpers)
target_compile_definitions(pty_test PRIVATE FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>")
add_dependencies(pty_test fake_tui)
roost_add_qt_test(server_test roostd/server_test.cpp roostd_lib)
roost_add_qt_test(channels_test roostd/channels_test.cpp roostd_lib)
roost_add_qt_test(warm_pool_test roostd/warm_pool_test.cpp roostd_lib)
target_compile_definitions(warm_pool_test PRIVATE FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>")
add_dependencies(warm_pool_test fake_tui)
roost_add_qt_test(manifest_test roostd/manifest_test.cpp roostd_lib roost_test_helpers)
# The keys of the built-in manifests of the build tree: no key without `when`
# that a key with `when` shadows.
roost_add_qt_test(builtin_keys_test roostd/builtin_keys_test.cpp roostd_lib)
target_compile_definitions(builtin_keys_test PRIVATE
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")

# The C ABI of the SDK (sdk/include/roost/plugin.h). layout.c and the sample
# plugin are C11 and -Werror on their own terms, not under roost::compile_options.
add_executable(sdk_layout sdk/layout.c)
target_link_libraries(sdk_layout PRIVATE RoostSdk::sdk)
target_compile_options(sdk_layout PRIVATE -Wall -Wextra -Werror -pedantic)
set_target_properties(sdk_layout PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF)
# Plugins loaded the way roost loads one; hidden visibility, so that only what
# ROOST_PLUGIN exports can be found. The C sample is built twice, under two
# ids, to load two plugins into one process.
foreach(_sample sdk_sample_plugin sdk_sample_plugin_two)
    add_library(${_sample} MODULE sdk/sample_plugin.c)
    target_link_libraries(${_sample} PRIVATE RoostSdk::sdk)
    target_compile_options(${_sample} PRIVATE -Wall -Wextra -Werror -pedantic
        -Wmissing-prototypes -Wstrict-prototypes)
    set_target_properties(${_sample} PROPERTIES C_STANDARD 11
        C_STANDARD_REQUIRED ON C_EXTENSIONS OFF C_VISIBILITY_PRESET hidden
        PREFIX "")
endforeach()
target_compile_definitions(sdk_sample_plugin_two PRIVATE
    ROOST_PLUGIN_ID="sample_two")
# The header as C++17 and C++23 under the warnings of the project and -Werror,
# as libraries with hidden visibility: the C linkage of the exports is checked
# on what the linker made.
foreach(_std 17 23)
    add_library(sdk_header_cxx${_std} MODULE sdk/header_cpp.cpp)
    target_link_libraries(sdk_header_cxx${_std} PRIVATE
        roost::compile_options RoostSdk::sdk)
    set_target_properties(sdk_header_cxx${_std} PROPERTIES
        CXX_STANDARD ${_std} CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON PREFIX "")
    target_compile_options(sdk_header_cxx${_std} PRIVATE -Werror
        -Wmissing-prototypes)
    # The C++ wrapper roost/plugin.hpp under the same warnings and standards.
    add_library(sdk_header_hpp${_std} MODULE sdk/header_hpp.cpp)
    target_link_libraries(sdk_header_hpp${_std} PRIVATE
        roost::compile_options RoostSdk::sdk)
    set_target_properties(sdk_header_hpp${_std} PROPERTIES
        CXX_STANDARD ${_std} CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON PREFIX "")
    target_compile_options(sdk_header_hpp${_std} PRIVATE -Werror
        -Wmissing-prototypes)
endforeach()
roost_add_qt_test(sdk_layout_test sdk/sdk_layout_test.cpp RoostSdk::sdk)
target_compile_definitions(sdk_layout_test PRIVATE
    LAYOUT_PROGRAM_PATH="$<TARGET_FILE:sdk_layout>"
    SAMPLE_PLUGIN_PATH="$<TARGET_FILE:sdk_sample_plugin>"
    SAMPLE_PLUGIN_TWO_PATH="$<TARGET_FILE:sdk_sample_plugin_two>"
    HEADER_CXX17_PLUGIN_PATH="$<TARGET_FILE:sdk_header_cxx17>"
    HEADER_CXX23_PLUGIN_PATH="$<TARGET_FILE:sdk_header_cxx23>"
    HEADER_HPP17_PLUGIN_PATH="$<TARGET_FILE:sdk_header_hpp17>"
    HEADER_HPP23_PLUGIN_PATH="$<TARGET_FILE:sdk_header_hpp23>"
    LAYOUT_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/sdk/layout-0.1.txt")
add_dependencies(sdk_layout_test sdk_layout sdk_sample_plugin
    sdk_sample_plugin_two sdk_header_cxx17 sdk_header_cxx23
    sdk_header_hpp17 sdk_header_hpp23)
# roost/plugin_qt.hpp, the helpers for a plugin that links QtCore.
roost_add_qt_test(plugin_qt_test sdk/plugin_qt_test.cpp RoostSdk::sdk)
# The SDK as a package: `cmake --install --component sdk`, then a plugin outside
# the tree (tests/sdk/projects/hello) built against it. The install of the component
# `roost` needs everything built, as in install_layout_test.
roost_add_qt_test(sdk_install_test sdk/sdk_install_test.cpp RoostSdk::sdk
    roost_test_helpers)
target_compile_definitions(sdk_install_test PRIVATE
    CMAKE_COMMAND="${CMAKE_COMMAND}"
    BUILD_DIR="${PROJECT_BINARY_DIR}"
    HELLO_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/sdk/projects/hello"
    INTREE_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/sdk/projects/intree"
    SDK_SOURCE_DIR="${PROJECT_SOURCE_DIR}/sdk"
    CMAKE_GENERATOR_NAME="${CMAKE_GENERATOR}"
    C_COMPILER="${CMAKE_C_COMPILER}"
    MAKE_PROGRAM="${CMAKE_MAKE_PROGRAM}")
add_dependencies(sdk_install_test roost roostd claude-adapter codex-adapter
    notifications-backend notifications_library sessions_qml logs_qml)
# `cmake --install` writes install_manifest_<component>.txt into the build
# directory: this test and install_layout_test both install `roost` there.
set_tests_properties(sdk_install_test PROPERTIES RESOURCE_LOCK install_build_dir)
# A native plugin built outside the tree (tests/sdk/projects/fixtures) against
# the installed SDK, loaded by the real roostd and the window's loader; the
# incompatible ones are refused with their versions in the message. The install
# of `sdk` writes install_manifest_sdk.txt into the build directory, as
# sdk_install_test does.
roost_add_qt_test(sdk_out_of_tree_test sdk/sdk_out_of_tree_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(sdk_out_of_tree_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    CMAKE_COMMAND="${CMAKE_COMMAND}"
    BUILD_DIR="${PROJECT_BINARY_DIR}"
    FIXTURES_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/sdk/projects/fixtures"
    CMAKE_GENERATOR_NAME="${CMAKE_GENERATOR}"
    C_COMPILER="${CMAKE_C_COMPILER}"
    CXX_COMPILER="${CMAKE_CXX_COMPILER}"
    MAKE_PROGRAM="${CMAKE_MAKE_PROGRAM}"
    BUILD_TYPE="${CMAKE_BUILD_TYPE}"
    OSX_ARCHITECTURES="${CMAKE_OSX_ARCHITECTURES}"
    OSX_DEPLOYMENT_TARGET="${CMAKE_OSX_DEPLOYMENT_TARGET}")
add_dependencies(sdk_out_of_tree_test roostd)
set_tests_properties(sdk_out_of_tree_test PROPERTIES
    LABELS sdk TIMEOUT 300 RESOURCE_LOCK install_build_dir)
# The Qt tier: a native plugin whose library is also the plugin of its QML
# module (tests/sdk/projects/qml), built against the installed SDK and the Qt of
# this build, loaded by the real roostd and the window's loader; one QtCore and
# one image of the library in the process. The install of `sdk` writes
# install_manifest_sdk.txt into the build directory, as the tests above.
roost_add_qt_test(sdk_qt_tier_test sdk/sdk_qt_tier_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(sdk_qt_tier_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    CMAKE_COMMAND="${CMAKE_COMMAND}"
    BUILD_DIR="${PROJECT_BINARY_DIR}"
    QML_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/sdk/projects/qml"
    CHECK_EXPORTS_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/sdk/check_library_exports.cmake"
    QT6_DIR="${Qt6_DIR}"
    CMAKE_GENERATOR_NAME="${CMAKE_GENERATOR}"
    C_COMPILER="${CMAKE_C_COMPILER}"
    CXX_COMPILER="${CMAKE_CXX_COMPILER}"
    MAKE_PROGRAM="${CMAKE_MAKE_PROGRAM}"
    BUILD_TYPE="${CMAKE_BUILD_TYPE}"
    OSX_ARCHITECTURES="${CMAKE_OSX_ARCHITECTURES}"
    OSX_DEPLOYMENT_TARGET="${CMAKE_OSX_DEPLOYMENT_TARGET}")
add_dependencies(sdk_qt_tier_test roostd)
set_tests_properties(sdk_qt_tier_test PROPERTIES
    LABELS sdk TIMEOUT 300 RESOURCE_LOCK install_build_dir)

# The sample samples/session-stats, a native plugin of the Qt tier built outside
# the tree against the installed SDK and the Qt of this build: the real roostd
# with the fixture backend as the agent, the window's loader, the panel's counts.
roost_add_qt_test(session_stats_sample_test sdk/session_stats_sample_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(session_stats_sample_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>"
    CMAKE_COMMAND="${CMAKE_COMMAND}"
    BUILD_DIR="${PROJECT_BINARY_DIR}"
    SAMPLE_SOURCE_DIR="${PROJECT_SOURCE_DIR}/samples/session-stats"
    QT6_DIR="${Qt6_DIR}"
    CMAKE_GENERATOR_NAME="${CMAKE_GENERATOR}"
    C_COMPILER="${CMAKE_C_COMPILER}"
    CXX_COMPILER="${CMAKE_CXX_COMPILER}"
    MAKE_PROGRAM="${CMAKE_MAKE_PROGRAM}"
    BUILD_TYPE="${CMAKE_BUILD_TYPE}"
    OSX_ARCHITECTURES="${CMAKE_OSX_ARCHITECTURES}"
    OSX_DEPLOYMENT_TARGET="${CMAKE_OSX_DEPLOYMENT_TARGET}")
add_dependencies(session_stats_sample_test roostd fixture_backend)
set_tests_properties(session_stats_sample_test PROPERTIES
    LABELS sdk TIMEOUT 300 RESOURCE_LOCK install_build_dir)

# The template templates/plugin-native, as installed in `sdk`: a copy of it with
# another id (CMakeLists.txt only) built against the installed SDK and the Qt of
# this build, loaded by the real roostd, its panel opened in the window.
roost_add_qt_test(plugin_native_template_test sdk/plugin_native_template_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(plugin_native_template_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    CMAKE_COMMAND="${CMAKE_COMMAND}"
    BUILD_DIR="${PROJECT_BINARY_DIR}"
    QT6_DIR="${Qt6_DIR}"
    CMAKE_GENERATOR_NAME="${CMAKE_GENERATOR}"
    C_COMPILER="${CMAKE_C_COMPILER}"
    CXX_COMPILER="${CMAKE_CXX_COMPILER}"
    MAKE_PROGRAM="${CMAKE_MAKE_PROGRAM}"
    BUILD_TYPE="${CMAKE_BUILD_TYPE}"
    OSX_ARCHITECTURES="${CMAKE_OSX_ARCHITECTURES}"
    OSX_DEPLOYMENT_TARGET="${CMAKE_OSX_DEPLOYMENT_TARGET}")
add_dependencies(plugin_native_template_test roostd)
set_tests_properties(plugin_native_template_test PROPERTIES
    LABELS sdk TIMEOUT 300 RESOURCE_LOCK install_build_dir)

# roost/plugin.hpp at C++14 gives its own #error and stops there (-Wfatal-errors:
# nothing from inside the header), same method as below.
add_test(NAME sdk_header_hpp_needs_cxx17
    COMMAND ${CMAKE_CXX_COMPILER} -std=c++14 -fsyntax-only -Wfatal-errors
        -I${PROJECT_SOURCE_DIR}/sdk/include ${CMAKE_CURRENT_SOURCE_DIR}/sdk/cxx14.cpp)
set_tests_properties(sdk_header_hpp_needs_cxx17 PROPERTIES
    PASS_REGULAR_EXPRESSION "roost/plugin.hpp needs C\\+\\+17 or newer"
    FAIL_REGULAR_EXPRESSION "is_invocable_v|scoped_lock")
# Without ROOST_SDK_UNSTABLE_API the header does not compile. The test passes
# when the compiler prints the #error of the header: with a regular expression
# set ctest ignores the exit code, and WILL_FAIL would invert the match, so a
# build that fails for another reason (a wrong path) fails the test.
add_test(NAME sdk_header_needs_unstable_macro
    COMMAND ${CMAKE_C_COMPILER} -std=c11 -fsyntax-only
        -I${PROJECT_SOURCE_DIR}/sdk/include ${CMAKE_CURRENT_SOURCE_DIR}/sdk/no_macro.c)
set_tests_properties(sdk_header_needs_unstable_macro PROPERTIES
    PASS_REGULAR_EXPRESSION "SDK 0.x is unstable, define ROOST_SDK_UNSTABLE_API")
# The library of notifications (plugins/notifications/window), as the linker
# made it: the three functions of the SDK and nothing else.
add_test(NAME notifications_library_exports
    COMMAND ${CMAKE_COMMAND}
        -DLIBRARY=$<TARGET_FILE:notifications_library>
        -DEXPORTS=${PROJECT_SOURCE_DIR}/sdk/cmake/RoostSdkExports.txt
        -P ${CMAKE_CURRENT_SOURCE_DIR}/sdk/check_library_exports.cmake)

# The loader of native libraries of the window (src/sdk_host): real dlopen of
# the plugins of tests/sdk_host, built as roost_add_plugin lays them out.
add_subdirectory(sdk_host)
roost_add_qt_test(native_library_test sdk_host/native_library_test.cpp
    roost_sdk_host)
target_compile_definitions(native_library_test PRIVATE
    SDK_HOST_FIXTURES_DIR="${CMAKE_CURRENT_BINARY_DIR}/sdk_host")
add_dependencies(native_library_test
    sdk_host_fixture_ok sdk_host_fixture_twin sdk_host_fixture_qt68
    sdk_host_fixture_tiny_info sdk_host_fixture_old_info
    sdk_host_fixture_bad_encoding sdk_host_fixture_no_query
    sdk_host_fixture_other_id sdk_host_fixture_other_minor
    sdk_host_fixture_init_fails sdk_host_fixture_missing_dep
    sdk_host_fixture_undefined_symbol sdk_host_fixture_no_id)

# The roost_host table of a plugin over the API of a window (src/sdk_host/
# host.hpp): the real roostd with a fixture backend, windows of the real code
# and the lifetime rules of sdk/include/roost/plugin.h, called as C calls them.
roost_add_qt_test(host_calls_test sdk_host/host_calls_test.cpp
    roost_sdk_host roost_app roost_qml_api roost_qml_apiplugin
    roost_test_helpers Qt6::Gui Qt6::Qml)
target_compile_definitions(host_calls_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>"
    SDK_HOST_FIXTURES_DIR="${CMAKE_CURRENT_BINARY_DIR}/sdk_host")
# sdk_host_fixture_cpp_ok: the plugin on the C++ wrapper that it loads.
add_dependencies(host_calls_test roostd fixture_backend
    sdk_host_fixture_cpp_ok sdk_host_fixture_cpp_throws
    sdk_host_fixture_cpp_throws_after_call sdk_host_fixture_init_pending)

# What the plugin is handed as the text of a result or an event: the frame's
# own bytes for roostd, the serialization for the window; a scripted roostd.
roost_add_qt_test(host_frame_text_test sdk_host/host_frame_text_test.cpp
    roost_sdk_host roost_app roost_qml_api roost_qml_apiplugin
    roost_test_helpers Qt6::Gui Qt6::Qml)

# A plugin backend that misbehaves on request.
qt_add_executable(fixture_backend helpers/fixture_backend.cpp)
target_link_libraries(fixture_backend PRIVATE roost::compile_options Qt6::Core)

roost_add_qt_test(backend_test roostd/backend_test.cpp roostd_lib)
target_compile_definitions(backend_test PRIVATE
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>")
add_dependencies(backend_test fixture_backend)

roost_add_qt_test(dump_test roostd/dump_test.cpp roostd_lib)
roost_add_qt_test(log_file_test roostd/log_file_test.cpp roostd_lib)
roost_add_qt_test(plugins_test roostd/plugins_test.cpp roostd_lib)
target_compile_definitions(plugins_test PRIVATE
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>")
add_dependencies(plugins_test fixture_backend)
roost_add_qt_test(plugins_list_test roostd/plugins_list_test.cpp roostd_lib)
target_compile_definitions(plugins_list_test PRIVATE
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>")
add_dependencies(plugins_list_test fixture_backend)
roost_add_qt_test(plugins_disabled_test roostd/plugins_disabled_test.cpp roostd_lib)
# Reload with the fixture backends in this process, the keymap in the real roostd.
roost_add_qt_test(plugins_reload_test roostd/plugins_reload_test.cpp roostd_lib roost_test_helpers)
target_compile_definitions(plugins_reload_test PRIVATE
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>"
    ROOSTD_PATH="$<TARGET_FILE:roostd>")
add_dependencies(plugins_reload_test fixture_backend roostd)
roost_add_qt_test(store_service_test roostd/store_service_test.cpp roostd_lib)
roost_add_qt_test(agents_test roostd/agents_test.cpp roostd_lib)
target_compile_definitions(agents_test PRIVATE
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>")
add_dependencies(agents_test fixture_backend)
# Pure: the time is passed in; no threads.
roost_add_qt_test(waiting_since_test roostd/waiting_since_test.cpp roostd_lib)
roost_add_qt_test(plugin_bus_test roostd/plugin_bus_test.cpp roostd_lib)
target_compile_definitions(plugin_bus_test PRIVATE
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>")
add_dependencies(plugin_bus_test fixture_backend)
roost_add_qt_test(session_channels_test roostd/session_channels_test.cpp roostd_lib)
target_compile_definitions(session_channels_test PRIVATE
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>")
add_dependencies(session_channels_test fake_tui fixture_backend)

# Real zsh, bash and fish started by SessionChannels, with the scripts of the
# build tree (src/roostd/shell-integration, copied next to bin/).
roost_add_qt_test(shell_integration_test roostd/shell_integration_test.cpp roostd_lib)

# The real binary, started as a process.
roost_add_qt_test(roostd_test roostd/roostd_test.cpp)
target_compile_definitions(roostd_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>")
add_dependencies(roostd_test roostd fixture_backend)
roost_add_qt_test(roostd_store_test roostd/roostd_store_test.cpp)
target_compile_definitions(roostd_store_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>")
add_dependencies(roostd_store_test roostd)
roost_add_qt_test(keymap_service_test roostd/keymap_service_test.cpp roost_test_helpers)
target_compile_definitions(keymap_service_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>")
add_dependencies(keymap_service_test roostd)
# The pre-scan of roostd's arguments for --log, which sets the message pattern.
roost_add_qt_test(log_option_test roostd/log_option_test.cpp roostd_lib)
# logs.counts: the service over a Server of this process, and the real roostd
# counting its own warnings.
roost_add_qt_test(log_counts_service_test roostd/log_counts_service_test.cpp roostd_lib roost_test_helpers)
target_compile_definitions(log_counts_service_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>")
add_dependencies(log_counts_service_test roostd)
# Threads log into the counter and the service is told through Qt's queue (so
# `threads`, not `threads_std`).
set_tests_properties(log_counts_service_test PROPERTIES LABELS threads)
# The stderr of a backend as log records: the real roostd, the fixture backend
# and the claude and codex adapters behind a fake `claude` and `codex`.
roost_add_qt_test(backend_stderr_test roostd/backend_stderr_test.cpp roostd_lib roost_test_helpers)
target_compile_definitions(backend_stderr_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>"
    CLAUDE_ADAPTER_PATH="$<TARGET_FILE:claude-adapter>"
    CODEX_ADAPTER_PATH="$<TARGET_FILE:codex-adapter>")
add_dependencies(backend_stderr_test roostd fixture_backend claude-adapter
    codex-adapter)

# The window comes up and renders a frame under the offscreen platform.
add_test(NAME roost_smoke COMMAND roost --no-spawn --smoke)
set_tests_properties(roost_smoke PROPERTIES
    # No roostd to find: the window waits for one (--no-spawn: it does not
    # start one), and the real socket of the user is left alone.
    ENVIRONMENT "${ROOST_TEST_ENVIRONMENT};ROOST_SOCKET=${CMAKE_CURRENT_BINARY_DIR}/roost_smoke.sock"
    TIMEOUT 30
)

# The developer mode starts too, with no roostd to find.
add_test(NAME roost_smoke_dev COMMAND roost --no-spawn --dev --smoke)
set_tests_properties(roost_smoke_dev PROPERTIES
    ENVIRONMENT "${ROOST_TEST_ENVIRONMENT};ROOST_SOCKET=${CMAKE_CURRENT_BINARY_DIR}/roost_smoke_dev.sock"
    TIMEOUT 30
)

# --version names the libghostty-vt the binary actually links, read from the
# library rather than its headers.
string(REPLACE "." "\\." _ghostty_vt_version_regex "${ROOST_GHOSTTY_VT_VERSION}")
string(REPLACE "." "\\." _roost_version_regex "${ROOST_VERSION_FULL}")
add_test(NAME roostd_version COMMAND roostd --version)
set_tests_properties(roostd_version PROPERTIES
    PASS_REGULAR_EXPRESSION "^roostd ${_roost_version_regex} \\(libghostty-vt ${_ghostty_vt_version_regex}[^)]*\\)"
)

# The Codex adapter over stdio, using the test binary as a fake App Server.
roost_add_qt_test(codex_adapter_test plugins/codex_adapter_test.cpp)
target_compile_definitions(codex_adapter_test PRIVATE
    CODEX_ADAPTER_PATH="$<TARGET_FILE:codex-adapter>")
add_dependencies(codex_adapter_test codex-adapter)

# The notifications plugin: the real roostd, the real backend and a fixture
# agent that reports the changes of state of its sessions.
roost_add_qt_test(notifications_test plugins/notifications_test.cpp
    roost_test_helpers)
target_compile_definitions(notifications_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>"
    NOTIFICATIONS_PLUGIN_DIR="${PROJECT_BINARY_DIR}/roost-plugins/notifications")
add_dependencies(notifications_test roostd fixture_backend notifications-backend)

# The keep-awake plugin: the real roostd, the real backend, a fixture agent and
# fake caffeinate and systemd-inhibit first in PATH (never the real ones).
roost_add_qt_test(keepawake_test plugins/keepawake_test.cpp roost_test_helpers keepawake_backend_lib)
target_compile_definitions(keepawake_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>"
    KEEPAWAKE_PLUGIN_DIR="${PROJECT_BINARY_DIR}/roost-plugins/keepawake")
add_dependencies(keepawake_test roostd fixture_backend keepawake-backend)

# The pulls plugin: the real roostd, the real backend, a fixture agent, a real
# git repository and a fake gh first in PATH (never the real one).
roost_add_qt_test(pulls_test plugins/pulls_test.cpp roost_test_helpers
    pulls_backend_lib)
target_compile_definitions(pulls_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>"
    FAKE_GH_PATH="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/pulls_fake_gh.sh"
    PULLS_PLUGIN_DIR="${PROJECT_BINARY_DIR}/roost-plugins/pulls")
add_dependencies(pulls_test roostd fixture_backend pulls-backend)

# The Linux notifier of the notifications plugin (D-Bus,
# org.freedesktop.Notifications): what needs no session bus (its own private
# bus, if dbus-daemon is installed). Built where Qt6::DBus is.
if(TARGET notifications_notifier_linux)
    roost_add_qt_test(linux_notifier_test plugins/linux_notifier_test.cpp
        notifications_notifier_linux)
endif()

# The identifiers of the macOS notification requests: plain functions, built
# and tested everywhere.
roost_add_qt_test(notification_ids_test plugins/notification_ids_test.cpp
    notifications_window_lib)

# The macOS notifier of the notifications plugin (UNUserNotificationCenter):
# what it does outside an application bundle. The notification itself needs
# roost.app and the user's permission: by hand.
if(TARGET notifications_notifier_macos)
    roost_add_qt_test(mac_notifier_test plugins/mac_notifier_test.cpp
        notifications_notifier_macos)
endif()

# The windows' side of the desktop notifications: the real roostd, the real
# notifications plugin and a fixture agent, with windows of the real controller
# (over the host of the plugin and the window's own methods) and a notifier that
# records.
roost_add_qt_test(window_notifications_test plugins/window_notifications_test.cpp
    notifications_window_lib roost_app roost_qml_api roost_test_helpers Qt6::Gui)
target_compile_definitions(window_notifications_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>"
    NOTIFICATIONS_PLUGIN_DIR="${PROJECT_BINARY_DIR}/roost-plugins/notifications")
add_dependencies(window_notifications_test roostd fixture_backend notifications-backend)
# A click from a thread of its own (the notification center of macOS).
set_tests_properties(window_notifications_test PROPERTIES LABELS threads)

# The library of the notifications plugin as the window loads it: the real
# libnotifications through src/sdk_host in a process with no bundle, over the
# real roostd and backend.
roost_add_qt_test(notifications_plugin_load_test plugins/notifications_plugin_load_test.cpp
    roost_app roost_qml_api roost_test_helpers Qt6::Gui)
target_compile_definitions(notifications_plugin_load_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    NOTIFICATIONS_PLUGIN_DIR="${PROJECT_BINARY_DIR}/roost-plugins/notifications")
add_dependencies(notifications_plugin_load_test roostd notifications-backend
    notifications_library)

# The core keeps no notification code: the executable has none of the symbols
# of the notifier or of the controller (they are in the library of the plugin,
# the control that the check does find them).
set(ROOST_NOTIFIER_SYMBOLS
    "DesktopNotifier|WindowNotifications|NotificationIdentifier|ActivatedNotificationId")
add_test(NAME roost_has_no_notifier_code
    COMMAND ${CMAKE_COMMAND}
        -DBINARY=$<TARGET_FILE:roost> -DPATTERN=${ROOST_NOTIFIER_SYMBOLS}
        -DEXPECT=absent -P ${CMAKE_CURRENT_SOURCE_DIR}/sdk/check_symbols.cmake)
add_test(NAME notifications_library_has_notifier_code
    COMMAND ${CMAKE_COMMAND}
        -DBINARY=$<TARGET_FILE:notifications_library> -DPATTERN=${ROOST_NOTIFIER_SYMBOLS}
        -DEXPECT=present -P ${CMAKE_CURRENT_SOURCE_DIR}/sdk/check_symbols.cmake)

# The window's own methods of the dispatcher (window.get, window.changed,
# window.shownSessions, window.raise) and the local events under them, with
# windows of the real code over the real roostd and a fixture backend.
roost_add_qt_test(window_methods_test roost/window_methods_test.cpp
    roost_app roost_qml_api roost_qml_apiplugin roost_test_helpers Qt6::Gui
    Qt6::Qml)
target_compile_definitions(window_methods_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>")
add_dependencies(window_methods_test roostd fixture_backend)

# The runner of the commands of that plugin: the limits, on the real bash.
roost_add_qt_test(notifications_runner_test plugins/notifications_runner_test.cpp
    notifications_backend_lib roost_test_helpers)

# The Claude adapter: its parsing, then the real binary over stdio.
roost_add_qt_test(claude_adapter_test plugins/claude_adapter_test.cpp claude_adapter_lib)
target_compile_definitions(claude_adapter_test PRIVATE
    CLAUDE_ADAPTER_PATH="$<TARGET_FILE:claude-adapter>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
add_dependencies(claude_adapter_test claude-adapter)

# The readiness of the chat reading: the install of the pinned adapter archive,
# the real binary over stdio against a local HTTP server of the test and its own
# ROOST_DATA; nothing leaves the machine.
roost_add_qt_test(claude_chat_runtime_test plugins/claude_chat_runtime_test.cpp
    claude_adapter_lib)
target_compile_definitions(claude_chat_runtime_test PRIVATE
    CLAUDE_ADAPTER_PATH="$<TARGET_FILE:claude-adapter>"
    PINNED_RECORD="${PROJECT_SOURCE_DIR}/plugins/claude/backend/claude-acp.json")
add_dependencies(claude_chat_runtime_test claude-adapter)

# A stand-in for claude-agent-acp: ACP v1 over stdio, plays the streams of
# tests/fixtures/claude_acp/ for `_session/read`.
qt_add_executable(fake_acp_adapter helpers/fake_acp_adapter.cpp)
target_link_libraries(fake_acp_adapter PRIVATE roost::compile_options Qt6::Core)
target_compile_definitions(fake_acp_adapter PRIVATE
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")

# The reading of the chats: the real claude-adapter over stdio with the test as
# its roostd, a fake `claude` for the listing and fake_acp_adapter as the
# installed adapter.
roost_add_qt_test(claude_chat_reader_test plugins/claude_chat_reader_test.cpp
    claude_adapter_lib)
target_compile_definitions(claude_chat_reader_test PRIVATE
    CLAUDE_ADAPTER_PATH="$<TARGET_FILE:claude-adapter>"
    FAKE_ACP_PATH="$<TARGET_FILE:fake_acp_adapter>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
add_dependencies(claude_chat_reader_test claude-adapter fake_acp_adapter)
# The backend reads the files of the sessions in a thread of its own.
set_tests_properties(claude_chat_reader_test PROPERTIES LABELS threads)

# The dialogs of a session answered in the chat: the real helper of the hook,
# the real adapter behind a fake `claude`, the test as roostd.
roost_add_qt_test(claude_dialog_test plugins/claude_dialog_test.cpp
    claude_adapter_lib)
target_compile_definitions(claude_dialog_test PRIVATE
    CLAUDE_ADAPTER_PATH="$<TARGET_FILE:claude-adapter>"
    DIALOG_HOOK_PATH="$<TARGET_FILE:roost-claude-hook>"
    MARKETPLACE_DIR="${PROJECT_SOURCE_DIR}/plugins/claude/marketplace"
    FAKE_ACP_PATH="$<TARGET_FILE:fake_acp_adapter>")
target_include_directories(claude_dialog_test PRIVATE ${PROJECT_SOURCE_DIR}/src)
add_dependencies(claude_dialog_test claude-adapter roost-claude-hook fake_acp_adapter)

# ClaudeRun on a run that cannot start, in a child process of its own.
roost_add_qt_test(claude_run_test plugins/claude_run_test.cpp claude_adapter_lib)

# The status line of the chat: the cut of the output, the setting and the trust
# of the workspace, the JSON on stdin; no process.
roost_add_qt_test(claude_status_line_test plugins/claude_status_line_test.cpp
    claude_adapter_lib)
target_compile_definitions(claude_status_line_test PRIVATE
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")

# The relay of the status line of Claude Code (wrap, unwrap, the edit of
# settings.json) and its real run by /bin/sh; temporary directories only.
roost_add_qt_test(claude_status_relay_test plugins/claude_status_relay_test.cpp
    claude_adapter_lib)
target_compile_definitions(claude_status_relay_test PRIVATE
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")

# The mapping of `session/update` of the ACP adapter to chat items, on the
# streams of tests/fixtures/claude_acp/.
roost_add_qt_test(chat_items_test plugins/chat_items_test.cpp claude_adapter_lib)
target_compile_definitions(chat_items_test PRIVATE
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")

# The files of a session, from the paths of its transcripts.
roost_add_qt_test(session_files_test plugins/session_files_test.cpp
    claude_adapter_lib)
target_compile_definitions(session_files_test PRIVATE
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    MARKETPLACE_DIR="${PROJECT_SOURCE_DIR}/plugins/claude/marketplace")

# The commands of the Claude plugin: the adapter binary behind a fake `claude`,
# and the manifest of the built plugin through the real roostd.
roost_add_qt_test(claude_commands_test plugins/claude_commands_test.cpp roost_api
    roost_test_lifeline)
target_compile_definitions(claude_commands_test PRIVATE
    CLAUDE_ADAPTER_PATH="$<TARGET_FILE:claude-adapter>"
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(claude_commands_test roostd claude-adapter)

# The real roostd with the real Claude plugin, behind a fake `claude`.
roost_add_qt_test(claude_e2e_test plugins/claude_e2e_test.cpp roost_api
    roost_test_lifeline)
target_compile_definitions(claude_e2e_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(claude_e2e_test roostd fake_tui claude-adapter)

# The window's IO thread against the real roostd, the real Claude plugin and a
# fake `claude`.
roost_add_qt_test(io_thread_test terminal/io_thread_test.cpp roost_terminal
    roost_test_lifeline)
target_compile_definitions(io_thread_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(io_thread_test roostd fake_tui claude-adapter)

# The channel logic of a terminal panel against the real roostd with two
# fixture plugins whose agents attach to fake_tui.
roost_add_qt_test(session_pane_test terminal/session_pane_test.cpp
    roost_terminal roost_test_terminal_helpers)
target_compile_definitions(session_pane_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>")
add_dependencies(session_pane_test roostd fake_tui fixture_backend)

# The warm terminals of the window against the real roostd, fixture plugins
# whose agents attach to fake_tui: what stays warm, what is dropped, what
# roostd is told.
roost_add_qt_test(warm_terminals_test terminal/warm_terminals_test.cpp
    roost_terminal roost_test_terminal_helpers)
target_compile_definitions(warm_terminals_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>")
add_dependencies(warm_terminals_test roostd fake_tui fixture_backend)

# The developer mode: one TerminalItem wired to a session of the real roostd,
# and the roost executable started with --session against it.
roost_add_qt_test(single_session_test roost/single_session_test.cpp roost_app
    roost_test_lifeline)
target_compile_definitions(single_session_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    ROOST_PATH="$<TARGET_FILE:roost>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(single_session_test roostd roost fake_tui claude-adapter)

# The window's API against the real roostd with a plugin whose backend is the
# fixture: the services and the dispatcher, the thread check.
foreach(_api_test api_dispatcher_test api_bus_test api_connection_test
        api_sessions_test api_store_test api_reconnect_test
        api_interleaving_test api_unavailable_test api_keymap_test)
    roost_add_qt_test(${_api_test} api/${_api_test}.cpp roost_api roost_test_helpers)
    target_compile_definitions(${_api_test} PRIVATE
        ROOSTD_PATH="$<TARGET_FILE:roostd>"
        FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>")
    add_dependencies(${_api_test} roostd fixture_backend)
endforeach()
roost_add_qt_test(api_thread_check_test api/api_thread_check_test.cpp roost_api)

# The singleton Roost of module Roost.Api, as QML calls it, against the real
# roostd and the fixture backend.
roost_add_qt_test(roost_calls_test qml_api/roost_calls_test.cpp
    roost_qml_api roost_qml_apiplugin roost_test_helpers Qt6::Qml)
target_compile_definitions(roost_calls_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>")
add_dependencies(roost_calls_test roostd fixture_backend)

# The owner of the calls from QML: a panel's calls end with the panel.
roost_add_qt_test(roost_call_owner_test qml_api/roost_call_owner_test.cpp
    roost_qml_api roost_qml_apiplugin roost_test_helpers Qt6::Qml)
target_compile_definitions(roost_call_owner_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>")
add_dependencies(roost_call_owner_test roostd fixture_backend)

# The window's loader of plugin panels, against the real roostd with plugins
# that have QML panels and the fixture backend.
roost_add_qt_test(plugin_loader_test roost/plugin_loader_test.cpp
    roost_app roost_qml_apiplugin roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(plugin_loader_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>")
add_dependencies(plugin_loader_test roostd fixture_backend)

# Commands that the window runs itself: a handler of the window comes before
# roostd, a panel's goes with the panel; a counting proxy sees what reaches
# roostd.
roost_add_qt_test(command_local_test roost/command_local_test.cpp
    roost_app roost_qml_apiplugin roost_test_helpers
    roost_test_terminal_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(command_local_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>")
add_dependencies(command_local_test roostd fixture_backend)

# The window's shell: Main.qml with its slots, the loader and the real roostd,
# and a refusing server for the version check.
roost_add_qt_test(shell_test roost/shell_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(shell_test PRIVATE ROOSTD_PATH="$<TARGET_FILE:roostd>")
add_dependencies(shell_test roostd)

# The plugin terminal: its panel terminal.view in the window of the shell, with
# a fixture list, against the real roostd with the real Claude plugin behind a
# fake claude.
roost_add_qt_test(terminal_panel_test roost/terminal_panel_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(terminal_panel_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins"
    TERMINAL_PLUGIN_DIR="${PROJECT_SOURCE_DIR}/plugins/terminal")
add_dependencies(terminal_panel_test roostd fake_tui claude-adapter)

# The terminal colours follow settings.theme: the answers of the real roostd to
# the queries of a fake TUI, and the default background of the window's terminal.
roost_add_qt_test(terminal_theme_test roost/terminal_theme_test.cpp
    roost_qml_api roost_qml_apiplugin roost_terminal roost_test_helpers
    Qt6::Qml)
target_compile_definitions(terminal_theme_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(terminal_theme_test roostd fake_tui claude-adapter)

# The plugin sessions: its panel sessions.list in the window of the shell, with
# the real terminal panel, against the real roostd with the real Claude plugin
# behind a fake claude.
roost_add_qt_test(sessions_panel_test roost/sessions_panel_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(sessions_panel_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins"
    SESSIONS_PLUGIN_DIR="${PROJECT_SOURCE_DIR}/plugins/sessions")
add_dependencies(sessions_panel_test roostd fake_tui claude-adapter sessions_qml)
# The raster of the fold mark at a device pixel ratio of 2 (a ratio is set per
# process, so the case is run again with QT_SCALE_FACTOR).
add_test(NAME sessions_panel_test_2x COMMAND sessions_panel_test
    TheSessionsAreUnderTheHeaderOfTheirCategory)
set_tests_properties(sessions_panel_test_2x PROPERTIES
    ENVIRONMENT "${ROOST_TEST_ENVIRONMENT};QT_SCALE_FACTOR=2")

# The click on a desktop notification in the window: the session opens as with
# Enter on its row (the command sessions.open of the sessions panel).
roost_add_qt_test(sessions_open_test roost/sessions_open_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(sessions_open_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(sessions_open_test roostd fake_tui claude-adapter sessions_qml
    notifications-backend)

# The view of the sessions panel: the head, the marks and the keys of the view.
roost_add_qt_test(sessions_view_test roost/sessions_view_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(sessions_view_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
# The footer of the agents lists codex too, and the window loads the logs
# panel: both are built with the test.
add_dependencies(sessions_view_test roostd fake_tui claude-adapter
    codex-adapter sessions_qml logs_qml)

# A session card dragged to another category in the sessions panel: real mouse
# events against the real roostd, and the category the daemon stored.
roost_add_qt_test(sessions_drag_test roost/sessions_drag_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(sessions_drag_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(sessions_drag_test roostd fake_tui claude-adapter sessions_qml)

# The signs of a row of the sessions panel: open, cursor, unread and waiting on
# one row, and the ring of the cursor only in the focused list.
roost_add_qt_test(sessions_signs_test roost/sessions_signs_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(sessions_signs_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(sessions_signs_test roostd fake_tui fixture_backend
    claude-adapter sessions_qml)

# The pull request of a session's branch in the list and in the terminal head
# (plugin pulls): the real roostd and backend, a real repository, a fake gh.
roost_add_qt_test(sessions_pulls_test roost/sessions_pulls_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(sessions_pulls_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FAKE_GH_PATH="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/pulls_fake_gh.sh"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(sessions_pulls_test roostd fake_tui claude-adapter pulls-backend chat_qml
    sessions_qml)

# The time a session has waited in its row of the sessions list: the real
# roostd stamps it, the panel's clock is set by the test.
roost_add_qt_test(sessions_waiting_test roost/sessions_waiting_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(sessions_waiting_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(sessions_waiting_test roostd fake_tui claude-adapter
    sessions_qml)

# The flat orders of the sessions list (waiting longest, recent activity):
# the command, the subtitle of the header, the rows, the cursor, the restart.
roost_add_qt_test(sessions_sort_test roost/sessions_sort_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(sessions_sort_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(sessions_sort_test roostd fake_tui claude-adapter
    sessions_qml)

# Roost.theme: the default tokens against the old literals, and the elements of
# the window and of the sessions panel against the tokens.
roost_add_qt_test(theme_test qml_api/theme_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(theme_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(theme_test roostd fake_tui claude-adapter sessions_qml)

# The fonts of settings.terminalFont and settings.uiFontSize: the cell and the
# grid of the terminal, the size the TUI reads from its PTY, the fonts of the
# window, the strip of problems.
roost_add_qt_test(font_settings_test qml_api/font_settings_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(font_settings_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(font_settings_test roostd fake_tui claude-adapter sessions_qml)

# The terminal tokens of Roost.theme: defaults, follow(), bad tokens.
roost_add_qt_test(theme_terminal_test qml_api/theme_terminal_test.cpp
    roost_qml_api Qt6::Qml)

# The commands of the sessions panel: d, x, r, R and n, their confirmations and
# notices, and the reopen of a respawned session.
roost_add_qt_test(sessions_commands_test roost/sessions_commands_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(sessions_commands_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_CODEX_PATH="$<TARGET_FILE:codex_adapter_test>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(sessions_commands_test roostd fake_tui claude-adapter codex_adapter_test sessions_qml)

# The keys of the sessions list as commands of the plugins `sessions` and
# `claude`: each letter, the palette, keymap.json, and the fields of the list.
roost_add_qt_test(sessions_list_keys_test roost/sessions_list_keys_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(sessions_list_keys_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(sessions_list_keys_test roostd fake_tui claude-adapter sessions_qml)

# The commands of the window in its shell: Ctrl+\ and Cmd+Shift+B are entries
# of the table of the plugin `shell`, and copy is the terminal panel's command.
roost_add_qt_test(shell_commands_test roost/shell_commands_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(shell_commands_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(shell_commands_test roostd fake_tui claude-adapter sessions_qml)

# The menus of the macOS bar and the tooltips of the toolbar: an item for every
# command of plugins.list with the key of the table, the key as text only.
roost_add_qt_test(menu_bar_test roost/menu_bar_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(menu_bar_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(menu_bar_test roostd fake_tui claude-adapter sessions_qml)
if(APPLE)
    target_link_libraries(menu_bar_test PRIVATE roost_test_key_down)
endif()

# The keys that the shell's MenuKeyFilter hands to the window before AppKit
# looks at the menu bar, decided on key-downs of AppKit (macOS only).
if(APPLE)
    roost_add_qt_test(menu_key_filter_test roost/menu_key_filter_test.cpp
        roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
        roost_test_sessions_window roost_test_key_down roost_test_helpers
        Qt6::Qml Qt6::Quick)
    target_compile_definitions(menu_key_filter_test PRIVATE
        ROOSTD_PATH="$<TARGET_FILE:roostd>"
        FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
        FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
        ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
    add_dependencies(menu_key_filter_test roostd fake_tui claude-adapter
        sessions_qml)
    set_tests_properties(menu_key_filter_test PROPERTIES LABELS "threads")

    # The state of the items of the bar: enabled, the titles of toggles, the
    # key window of Full Screen, the key of "Settings…".
    roost_add_qt_test(menu_items_test roost/menu_items_test.cpp
        roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
        roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
    target_compile_definitions(menu_items_test PRIVATE
        ROOSTD_PATH="$<TARGET_FILE:roostd>"
        FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
        FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
        ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
    add_dependencies(menu_items_test roostd fake_tui claude-adapter sessions_qml
        logs_qml)
    set_tests_properties(menu_items_test PROPERTIES LABELS "threads")
endif()

# The paste key of the terminal panel in the shell's window: terminal.paste from
# the table of the plugin `shell`, the clipboard of the system, and the bytes
# that reach the program.
roost_add_qt_test(terminal_paste_test roost/terminal_paste_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(terminal_paste_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(terminal_paste_test roostd fake_tui claude-adapter sessions_qml)

# The command palette in the window of the shell: its rows and marks from the
# manifests and the keymap table of the real roostd, Enter through the commands.
roost_add_qt_test(palette_test roost/palette_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(palette_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(palette_test roostd fake_tui fixture_backend claude-adapter sessions_qml)
# The raster of the search mark at a device pixel ratio of 2 (see
# sessions_panel_test_2x).
add_test(NAME palette_test_2x COMMAND palette_test TheFilterIsFuzzyCaseBlindAndStable)
set_tests_properties(palette_test_2x PROPERTIES
    ENVIRONMENT "${ROOST_TEST_ENVIRONMENT};QT_SCALE_FACTOR=2")

# The field of the palette in the top strip of the window (CommandCenter.qml):
# a click and the key open the same palette, plain text finds a session, ">"
# lists the commands, and the head of the terminal has no button for it.
roost_add_qt_test(command_center_test roost/command_center_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(command_center_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(command_center_test roostd fake_tui claude-adapter sessions_qml)

# The title bar of the main window on macOS (TitleBar): what a press in the top
# strip is (the empty part, a control, a traffic light), and that it does
# nothing under a Qt platform but cocoa.
roost_add_qt_test(title_bar_test roost/title_bar_test.cpp
    roost_shell roost_app Qt6::Qml Qt6::Quick)

# GUI tests (tests/helpers/gui_window.hpp): the real window on the window server
# of macOS and the mouse of the system, events posted at points of the screen.
# They take the screen and the pointer, so they run in CI only: without
# ROOST_GUI_TESTS=1 the binary exits with 77 before it touches a window system,
# and ctest reports it as skipped. CI runs label `gui` in a step of its own.
# The screen and the pointer are one for all of them: RESOURCE_LOCK.
if(APPLE)
    add_library(roost_test_gui STATIC
        helpers/gui_window.cpp helpers/gui_window_macos.mm)
    set_source_files_properties(helpers/gui_window_macos.mm
        PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    target_link_libraries(roost_test_gui PUBLIC
        roost_test_helpers Qt6::Quick Qt6::Test
        "-framework AppKit" "-framework ApplicationServices"
        "-framework Carbon")

    # The title bar of the main window (TitleBar) as a person meets it: the
    # field in the row of the traffic lights, a drag and a double click on the
    # empty strip, a press on the field, the traffic lights, the palette, full
    # screen.
    roost_add_qt_test(title_bar_gui_test roost/title_bar_gui_test.cpp
        roost_app roost_shell roost_shellplugin roost_qml_api
        roost_qml_apiplugin roost_test_sessions_window roost_test_gui
        Qt6::Qml Qt6::Quick)
    add_dependencies(title_bar_gui_test roostd fake_tui claude-adapter
        sessions_qml)
    set_tests_properties(title_bar_gui_test PROPERTIES
        SKIP_RETURN_CODE 77 LABELS gui RESOURCE_LOCK gui_screen)

    # The native menu bar (Main.qml, NativeMenuBar, MenuKeyFilter) as a person
    # meets it: keys of the keyboard of the system against the key equivalents
    # of the items, the items and their keys as AppKit and VoiceOver have
    # them, full screen, a non-Latin layout.
    roost_add_qt_test(menu_bar_gui_test roost/menu_bar_gui_test.cpp
        roost_app roost_shell roost_shellplugin roost_qml_api
        roost_qml_apiplugin roost_test_sessions_window roost_test_gui
        Qt6::Qml Qt6::Quick)
    add_dependencies(menu_bar_gui_test roostd fake_tui claude-adapter
        sessions_qml)
    set_tests_properties(menu_bar_gui_test PROPERTIES
        SKIP_RETURN_CODE 77 LABELS gui RESOURCE_LOCK gui_screen)
endif()

# PaletteModel::BuildEntries on hand-written tables, for both platforms: the
# mark of captured input and the text of conflicts; pure data.
roost_add_qt_test(palette_entries_test roost/palette_entries_test.cpp
    roost_shell roost_app Qt6::Qml Qt6::Quick)

# The prompt of the sessions panel's footer: search, category and name.
roost_add_qt_test(sessions_prompt_test roost/sessions_prompt_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(sessions_prompt_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(sessions_prompt_test roostd fake_tui claude-adapter sessions_qml)

# The search field and the form of a new session of the sessions panel: the
# keys between the list, the field and the form, the draft, and the start of a
# session through the command of the agent.
roost_add_qt_test(sessions_form_test roost/sessions_form_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(sessions_form_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(sessions_form_test roostd fake_tui fixture_backend claude-adapter sessions_qml)
# Tab in the directory field reads the directory on a thread pool.
set_tests_properties(sessions_form_test PROPERTIES LABELS threads)

# A directory that claude does not trust, in the sessions panel: the dialog of
# the refusal, the terminal view that runs the start where claude asks, and the
# new session that opens once it is listed.
roost_add_qt_test(sessions_trust_test roost/sessions_trust_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(sessions_trust_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(sessions_trust_test roostd fake_tui claude-adapter sessions_qml)

# The key of a new session (Cmd+N, Ctrl+Shift+N): the form opens in the list of
# the keyboard, from the terminal too, and the program gets nothing.
roost_add_qt_test(sessions_new_key_test roost/sessions_new_key_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(sessions_new_key_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(sessions_new_key_test roostd fake_tui claude-adapter sessions_qml)

# The keys of the terminal font size (Cmd+=, Cmd+-, Cmd+0; Ctrl+Shift+ on
# Linux): the size in two windows and after a restart, the limits, the default.
roost_add_qt_test(terminal_font_keys_test roost/terminal_font_keys_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(terminal_font_keys_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(terminal_font_keys_test roostd fake_tui claude-adapter sessions_qml)

# The layout view of the window with two pairs of a list and a terminal: each
# list drives its own terminal, a pair leaves the other connected, a terminal
# that lost its session says so.
roost_add_qt_test(layout_view_test roost/layout_view_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(layout_view_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(layout_view_test roostd fake_tui claude-adapter sessions_qml)

# The layout is kept and comes back over a restart of roostd and the window:
# tree, sizes, links and the session of each list.
roost_add_qt_test(layout_restore_test roost/layout_restore_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(layout_restore_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(layout_restore_test roostd fake_tui claude-adapter sessions_qml)

# Editing the layout: split, tabs, close and links, as pure edits and through
# the window; every edit is one write of the layout document.
roost_add_qt_test(layout_edit_test roost/layout_edit_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(layout_edit_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(layout_edit_test roostd fake_tui claude-adapter sessions_qml)

# Reset the layout and undo layout edits: the default layout for the panels
# there are, the confirmation, the bounded history, and one write per edit.
roost_add_qt_test(layout_reset_undo_test roost/layout_reset_undo_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(layout_reset_undo_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(layout_reset_undo_test roostd fake_tui claude-adapter sessions_qml)

# Redo an undone layout edit: the command, the history it keeps and its key.
roost_add_qt_test(layout_redo_test roost/layout_redo_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(layout_redo_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(layout_redo_test roostd fake_tui claude-adapter sessions_qml)

# Swap a panel with another one and move a tab: the pure edits on trees, the
# menu items and commands in the window, and the layout after a restart.
roost_add_qt_test(layout_swap_tabs_test roost/layout_swap_tabs_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(layout_swap_tabs_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(layout_swap_tabs_test roostd fake_tui claude-adapter sessions_qml)

# Hide and show the lists of sessions: the state is one flag of the layout, a
# hidden list is collapsed and not closed, and the state survives a restart.
roost_add_qt_test(layout_lists_test roost/layout_lists_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(layout_lists_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(layout_lists_test roostd fake_tui claude-adapter sessions_qml)

# Move a panel and turn a split: the swap and the step out of a split, the
# turn, the menu items, the commands, the refusals, one write per edit.
roost_add_qt_test(layout_move_rotate_test roost/layout_move_rotate_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(layout_move_rotate_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(layout_move_rotate_test roostd fake_tui claude-adapter sessions_qml)

# The warning filter of the window tests: Qt's own animation timer warns about
# its driver when a pause animation follows an emptied timer (every ListView).
roost_add_qt_test(fail_on_warnings_test roost/fail_on_warnings_test.cpp
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
add_dependencies(fail_on_warnings_test roostd fake_tui claude-adapter sessions_qml)

# Into tabs and out of tabs from the panel menu, by mouse in the real window:
# the list and the terminal keep their places.
roost_add_qt_test(layout_tabs_menu_test roost/layout_tabs_menu_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(layout_tabs_menu_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(layout_tabs_menu_test roostd fake_tui claude-adapter
    sessions_qml)

# The header of a panel (PanelHeader.qml): title, the panel body under it, the
# menu and close buttons, their visibility and the keyboard.
roost_add_qt_test(panel_header_test roost/panel_header_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(panel_header_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(panel_header_test roostd fake_tui claude-adapter
    sessions_qml artifacts_qml)

# A panel that an edit names to take the keyboard waits while a popup holds
# it, and takes it when the popup closes.
roost_add_qt_test(layout_pending_focus_test roost/layout_pending_focus_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(layout_pending_focus_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(layout_pending_focus_test roostd fake_tui claude-adapter
    sessions_qml)

# The panels are cards and the card of the panel that had the keyboard last
# has the focus ring, also while a popup holds the keyboard.
roost_add_qt_test(layout_card_focus_test roost/layout_card_focus_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(layout_card_focus_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(layout_card_focus_test roostd fake_tui claude-adapter
    sessions_qml)

# The keys that move the keyboard between panels (Cmd+Alt+arrows, Cmd+] on
# macOS; Ctrl+Shift+arrows, Ctrl+Shift+] on Linux): by direction and round.
roost_add_qt_test(layout_focus_keys_test roost/layout_focus_keys_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(layout_focus_keys_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(layout_focus_keys_test roostd fake_tui claude-adapter
    sessions_qml logs_qml)

# The edges of the window against the light design: the gap between cards
# shows the canvas, and the menu bar row takes no room where the bar is native.
roost_add_qt_test(window_edges_test roost/window_edges_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(window_edges_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(window_edges_test roostd fake_tui claude-adapter
    sessions_qml)

# A tab the user clicks takes the keyboard and is stored as the shown one.
roost_add_qt_test(layout_tabs_choice_test roost/layout_tabs_choice_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(layout_tabs_choice_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(layout_tabs_choice_test roostd fake_tui claude-adapter
    sessions_qml)

# The default keys of the layout commands (split, close, move, hide the lists):
# real key presses in the real window.
roost_add_qt_test(layout_default_keys_test roost/layout_default_keys_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(layout_default_keys_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(layout_default_keys_test roostd fake_tui claude-adapter
    sessions_qml)

# The keys of the next and previous tab of a stack: the shown tab, the wrap,
# the keyboard and the stored tab.
roost_add_qt_test(layout_tab_keys_test roost/layout_tab_keys_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(layout_tab_keys_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(layout_tab_keys_test roostd fake_tui claude-adapter
    sessions_qml)

# Children of a split of size "fill" share the room equally; a drag of their
# divider is kept, and the divider is grabbed beside its line.
roost_add_qt_test(layout_fill_shares_test roost/layout_fill_shares_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(layout_fill_shares_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(layout_fill_shares_test roostd fake_tui claude-adapter
    sessions_qml)

# A panel declares its minimum size (`minimumWidth`, `minimumHeight`) and the
# split keeps its slot at least that big; the sessions list declares 200.
roost_add_qt_test(panel_minimum_test roost/panel_minimum_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(panel_minimum_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(panel_minimum_test roostd fake_tui claude-adapter
    sessions_qml)

# terminal.copy with two terminal panels runs in the one that has the focus.
roost_add_qt_test(terminal_copy_focus_test roost/terminal_copy_focus_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(terminal_copy_focus_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(terminal_copy_focus_test roostd fake_tui claude-adapter sessions_qml)

# The commands over a session that a terminal runs for the session it shows
# (claude.respawn, claude.remove by key, claude.stop from the palette).
roost_add_qt_test(terminal_session_keys_test roost/terminal_session_keys_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(terminal_session_keys_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(terminal_session_keys_test roostd fake_tui claude-adapter
    sessions_qml)

# The same commands where no terminal and no list can act on them (the keyboard
# in the bottom area, no terminal, no list, lists hidden): nothing happens.
roost_add_qt_test(session_keys_fallback_test roost/session_keys_fallback_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(session_keys_fallback_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(session_keys_fallback_test roostd fake_tui claude-adapter
    sessions_qml logs_qml)

# The keys of a program's input line in the terminal panel: Shift+arrows and,
# on macOS, the text-editing keys of Ghostty (Cmd+Left, Alt+Left, ...), as key
# events of the window.
roost_add_qt_test(terminal_edit_keys_test roost/terminal_edit_keys_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(terminal_edit_keys_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(terminal_edit_keys_test roostd fake_tui claude-adapter sessions_qml)

# The head of the terminal panel: the title and meta of the shown session, the
# buttons "Lists" and "Commands", clicked in the real window.
roost_add_qt_test(terminal_head_test roost/terminal_head_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_layout_check roost_test_helpers
    Qt6::Qml Qt6::Quick)
target_compile_definitions(terminal_head_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(terminal_head_test roostd fake_tui claude-adapter codex-adapter sessions_qml)

# The shell area under the work area: the key and the button of the status bar,
# the directory of the shell, hiding, killing with a question, the exit codes.
roost_add_qt_test(shell_area_test roost/shell_area_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_layout_check roost_test_helpers
    Qt6::Qml Qt6::Quick)
target_compile_definitions(shell_area_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(shell_area_test roostd fake_tui claude-adapter codex-adapter sessions_qml logs_qml)

# The panel terminal.shell: "Split with… Shell" starts a shell in the directory
# of the session, one shell per panel, a new one after a restart.
roost_add_qt_test(shell_panel_test roost/shell_panel_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_layout_check roost_test_helpers
    Qt6::Qml Qt6::Quick)
target_compile_definitions(shell_panel_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(shell_panel_test roostd fake_tui claude-adapter codex-adapter sessions_qml logs_qml)

# Warm terminals in the window: a switch to a warm session is one frame, and a
# window that restarts finds its session warm in roostd. Same setup as
# terminal_panel_test, with a proxy that counts the opens.
roost_add_qt_test(warm_switch_test roost/warm_switch_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_terminal_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(warm_switch_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(warm_switch_test roostd fake_tui claude-adapter)
# One binary under both render loops: the test checks that the sync ran in the
# thread the loop promises. Offscreen has a render thread only when threaded.
set_tests_properties(warm_switch_test PROPERTIES
    ENVIRONMENT "${ROOST_TEST_ENVIRONMENT};QSG_RENDER_LOOP=basic")
add_test(NAME warm_switch_test_threaded COMMAND warm_switch_test)
set_tests_properties(warm_switch_test_threaded PROPERTIES
    ENVIRONMENT "${ROOST_TEST_ENVIRONMENT};QSG_RENDER_LOOP=threaded"
    LABELS threads)

# The developer mode: the watcher reloads a plugin whose files changed on disk.
roost_add_qt_test(plugin_reload_test roost/plugin_reload_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(plugin_reload_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>")
add_dependencies(plugin_reload_test roostd)

# The template templates/plugin-qml: a copy of it with another id, loaded by the
# real roostd, its panel opened in the window. The template is read from the
# source tree; the build does not install it.
roost_add_qt_test(plugin_template_test roost/plugin_template_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(plugin_template_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    PLUGIN_TEMPLATE_DIR="${PROJECT_SOURCE_DIR}/templates/plugin-qml")
add_dependencies(plugin_template_test roostd)

# The native library of a plugin loads before its QML and shuts down after it:
# the fixtures of tests/sdk_host copied into the plugins directory of the real
# roostd, the window with the Shell and the PluginLoader.
roost_add_qt_test(native_plugin_test roost/native_plugin_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(native_plugin_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    SDK_HOST_FIXTURES_DIR="${CMAKE_CURRENT_BINARY_DIR}/sdk_host")
add_dependencies(native_plugin_test roostd
    sdk_host_fixture_ok sdk_host_fixture_other_minor
    sdk_host_fixture_static_init sdk_host_fixture_init_fails
    sdk_host_fixture_closing)

# The panel chat.view of the plugin chat: the real built plugin and the real
# window with the sessions list beside it, against the real roostd and a
# fixture backend that plays the agent `fixchat` (chat commands and events).
roost_add_qt_test(chat_panel_test roost/chat_panel_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(chat_panel_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
# The window loads every built plugin, so each one is built: a module or a
# backend that is not there is a warning, and a warning fails a case.
add_dependencies(chat_panel_test roostd fake_tui fixture_backend claude-adapter
    codex-adapter sessions_qml chat_qml logs_qml notifications-backend
    pulls-backend keepawake-backend)
# The binary is the longest of the suite and other tests end long before it, so
# ctest runs it in parts, at once: each takes every fourth case. A direct run
# has all of them.
set_tests_properties(chat_panel_test PROPERTIES
    ENVIRONMENT "${ROOST_TEST_ENVIRONMENT};ROOST_TEST_PART=1/4")
foreach(part RANGE 2 4)
    add_test(NAME chat_panel_test_${part} COMMAND chat_panel_test)
    set_tests_properties(chat_panel_test_${part} PROPERTIES
        ENVIRONMENT "${ROOST_TEST_ENVIRONMENT};ROOST_TEST_PART=${part}/4")
endforeach()
# The chat panel starts the thread of the colours of code (AsyncHighlighter,
# QThread) at its first fence with a language; the jobs cross by Qt's queue, and
# pictures are decoded in Qt's reader thread. The whole binary takes over three
# hours under TSan, so only the cases that use those threads carry `threads`.
add_test(NAME chat_panel_test_threads
    COMMAND chat_panel_test
    TheCodeOfAFenceThatNamesALanguageIsColoured
    ASelectionSurvivesTheColoursOfCodeComingInSomewhere
    ABlockOpeningWhileTheMessageStreamsKeepsTheTextEditAndTheSelection
    TheFeedShowsThePictureOfAUserMessage
    TheBubbleOfAPictureFollowsThePicture
    ABigPictureIsDecodedAtTheSizeItIsShown)
set_tests_properties(chat_panel_test_threads PROPERTIES
    ENVIRONMENT "${ROOST_TEST_ENVIRONMENT}"
    LABELS threads)

# The panel artifacts.view of the plugin artifacts: the real built plugin and
# the real window with the sessions list beside the panel, against the real
# roostd and a fixture backend that plays an agent with `files.*` commands.
roost_add_qt_test(artifacts_panel_test roost/artifacts_panel_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick Qt6::Network)
target_compile_definitions(artifacts_panel_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
# The window loads every built plugin, so each one is built.
add_dependencies(artifacts_panel_test roostd fake_tui fixture_backend
    claude-adapter codex-adapter sessions_qml chat_qml logs_qml artifacts_qml
    notifications-backend pulls-backend keepawake-backend)
# The drag of the divider over a Markdown table under the renderer of the app,
# QSGBatchRenderer: offscreen draws in software otherwise. The null RHI backend
# renders without a GPU; the render thread is the app's.
add_test(NAME artifacts_panel_test_rhi
    COMMAND artifacts_panel_test AMarkdownTableSurvivesADragOfTheDivider)
set_tests_properties(artifacts_panel_test_rhi PROPERTIES
    ENVIRONMENT "${ROOST_TEST_ENVIRONMENT};QT_QUICK_BACKEND=rhi;QSG_RHI_BACKEND=null;QSG_RENDER_LOOP=threaded"
    LABELS threads)

# The setting openInChat of the plugin chat: what a session opens in at the
# terminal of the default layout, its TUI or the panel chat.view. The real
# window and roostd, a fixture backend that plays an agent with a chat.
roost_add_qt_test(chat_view_switch_test roost/chat_view_switch_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(chat_view_switch_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(chat_view_switch_test roostd fake_tui fixture_backend
    claude-adapter codex-adapter sessions_qml chat_qml logs_qml
    notifications-backend pulls-backend keepawake-backend)
# As chat_panel_test: the panel chat.view runs the thread of the colours.
set_tests_properties(chat_view_switch_test PROPERTIES LABELS threads)

# The built-in list of sessions replaced by a plugin of the user: a copy of
# templates/plugin-qml with a list panel, `plugins.disabled` in the settings.
# The window is the unmodified build.
roost_add_qt_test(plugin_replace_test roost/plugin_replace_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(plugin_replace_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins"
    PLUGIN_TEMPLATE_DIR="${PROJECT_SOURCE_DIR}/templates/plugin-qml")
add_dependencies(plugin_replace_test roostd fake_tui claude-adapter sessions_qml)

# Roost.sessions, the list model over the session cache, as QML reads it.
roost_add_qt_test(roost_sessions_test qml_api/roost_sessions_test.cpp
    roost_qml_api roost_qml_apiplugin roost_test_helpers Qt6::Qml)
target_compile_definitions(roost_sessions_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>")
add_dependencies(roost_sessions_test roostd fixture_backend)

# Roost.logs: the counts of the window's records and of roostd's (the real
# roostd), the base of markSeen, a roostd that starts again, and the category
# of a plugin's QML records.
roost_add_qt_test(logs_test qml_api/logs_test.cpp
    roost_qml_api roost_qml_apiplugin roost_test_helpers Qt6::Qml)
target_compile_definitions(logs_test PRIVATE ROOSTD_PATH="$<TARGET_FILE:roostd>")
add_dependencies(logs_test roostd)

# The `session` property of TerminalItem: the item opens, draws and feeds a
# session of the real roostd by itself.
roost_add_qt_test(terminal_item_session_test qml_api/terminal_item_session_test.cpp
    roost_qml_api roost_qml_apiplugin roost_test_helpers roost_test_terminal_helpers
    Qt6::Qml Qt6::Quick)
target_compile_definitions(terminal_item_session_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>")
add_dependencies(terminal_item_session_test roostd fake_tui fixture_backend)

# A shell of the window's connection (shell.spawn, shell.kill) in a TerminalItem.
roost_add_qt_test(terminal_item_shell_test qml_api/terminal_item_shell_test.cpp
    roost_qml_api roost_qml_apiplugin roost_test_terminal_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(terminal_item_shell_test PRIVATE ROOSTD_PATH="$<TARGET_FILE:roostd>")
add_dependencies(terminal_item_shell_test roostd)

# The tests whose code runs on more than one thread carry the label
# `threads`. Those whose threads synchronise only through std primitives also
# carry `threads_std`: the tsan preset, against a binary Qt, runs only them.
# The rest hand data over through Qt (the event queue, the scene-graph sync),
# which TSan sees only in a Qt built with it: the tsan-qt preset, run nightly.
set_tests_properties(terminal_session_test PROPERTIES LABELS "threads;threads_std")
set_tests_properties(
    api_dispatcher_test
    api_bus_test
    api_connection_test
    api_interleaving_test
    api_reconnect_test
    api_sessions_test
    api_store_test
    api_keymap_test
    api_thread_check_test
    api_unavailable_test
    host_calls_test
    host_frame_text_test
    roost_calls_test
    roost_call_owner_test
    plugin_loader_test
    plugin_reload_test
    command_local_test
    shell_commands_test
    menu_bar_test
    terminal_paste_test
    sessions_new_key_test
    terminal_font_keys_test
    palette_test
    shell_test
    terminal_panel_test
    terminal_theme_test
    sessions_panel_test
    warm_switch_test
    roost_sessions_test
    logs_test
    io_thread_test
    single_session_test
    session_pane_test
    warm_terminals_test
    terminal_item_test
    terminal_item_session_test
    terminal_item_shell_test
    terminal_item_input_test
    terminal_item_paste_test
    terminal_item_mouse_test
    terminal_item_selection_test
    terminal_item_link_test
    terminal_paint_node_test
    PROPERTIES LABELS threads
)

# Memory of one terminal in the window (docs/prior-art.md §2.5). Not a test:
# not registered with ctest, built only where it can read the process memory.
if(APPLE)
    add_executable(terminal_memory bench/terminal_memory.cpp)
    target_link_libraries(terminal_memory PRIVATE roost_terminal)
endif()

# The rows of the sessions list, in plain C++.
roost_add_qt_test(sessions_rows_test plugins/sessions_rows_test.cpp sessions_list_lib)

# What the sessions list remembers and derives: the store document, colours,
# names, unread.
roost_add_qt_test(sessions_state_test plugins/sessions_state_test.cpp sessions_list_lib)

# The plugin's copy of the store's merge patch (it does not link roost core)
# against the store's own.
roost_add_qt_test(sessions_merge_patch_test plugins/sessions_merge_patch_test.cpp
    sessions_list_lib)

# The directory typed for a new session: what can be one, and how `~` is shown.
roost_add_qt_test(sessions_directory_test plugins/sessions_directory_test.cpp
    sessions_list_lib roost_test_helpers)

# SessionsList, the QML-facing model of the sessions list, over a fake source,
# and the module RoostSessions loaded from the plugin directory as the window
# does.
roost_add_qt_test(sessions_list_test plugins/sessions_list_test.cpp
    sessions_list_lib roost_qml_api roost_qml_apiplugin Qt6::Qml)
target_compile_definitions(sessions_list_test PRIVATE
    SESSIONS_QML_IMPORT_PATH="${PROJECT_BINARY_DIR}/roost-plugins/sessions/qml")
add_dependencies(sessions_list_test sessions_qml)

# The icon of an agent in the list: the user's folder, the bundled icons, the
# default, with the module loaded from the plugin directory.
roost_add_qt_test(agent_icon_test plugins/agent_icon_test.cpp
    roost_test_helpers Qt6::Qml)
target_compile_definitions(agent_icon_test PRIVATE
    SESSIONS_QML_IMPORT_PATH="${PROJECT_BINARY_DIR}/roost-plugins/sessions/qml")
add_dependencies(agent_icon_test sessions_qml)

# The install layout: `cmake --install` of this build into a temporary prefix,
# and the installed roostd against a fake `claude`. The test installs by itself,
# so the targets it installs are built first.
# The directory of Qt that the installed binaries must have in their run path
# (ROOST_INSTALL_RPATH_TO_QT): where the Qt of the build is, unless that is a
# directory the linker searches anyway, which CMake leaves out.
set(ROOST_TEST_QT_RUN_PATH "")
if(ROOST_INSTALL_RPATH_TO_QT)
    get_filename_component(_qt_lib_dir "${Qt6Core_DIR}/../.." ABSOLUTE)
    if(NOT _qt_lib_dir IN_LIST CMAKE_CXX_IMPLICIT_LINK_DIRECTORIES)
        set(ROOST_TEST_QT_RUN_PATH "${_qt_lib_dir}")
    endif()
endif()
roost_add_qt_test(install_layout_test install/install_layout_test.cpp
    roost_test_lifeline Qt6::Gui RoostSdk::sdk)
target_compile_definitions(install_layout_test PRIVATE
    CMAKE_COMMAND="${CMAKE_COMMAND}"
    BUILD_DIR="${PROJECT_BINARY_DIR}"
    SOURCE_DIR="${PROJECT_SOURCE_DIR}"
    PROJECT_VERSION_STRING="${PROJECT_VERSION}"
    BUNDLE_VERSION_STRING="${ROOST_BUNDLE_VERSION}"
    ROOST_VERSION_STRING="${ROOST_VERSION_FULL}"
    QT_RUN_PATH="${ROOST_TEST_QT_RUN_PATH}"
    CLAUDE_ADAPTER_FILE="$<TARGET_FILE_NAME:claude-adapter>"
    CODEX_ADAPTER_FILE="$<TARGET_FILE_NAME:codex-adapter>"
    NOTIFICATIONS_BACKEND_FILE="$<TARGET_FILE_NAME:notifications-backend>"
    PULLS_BACKEND_FILE="$<TARGET_FILE_NAME:pulls-backend>"
    NOTIFICATIONS_LIBRARY_FILE="$<TARGET_FILE_NAME:notifications_library>"
    SESSIONS_MODULE_FILE="$<TARGET_FILE_NAME:sessions_qml>"
    LOGS_MODULE_FILE="$<TARGET_FILE_NAME:logs_qml>"
    CHAT_MODULE_FILE="$<TARGET_FILE_NAME:chat_qml>"
    ARTIFACTS_MODULE_FILE="$<TARGET_FILE_NAME:artifacts_qml>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
add_dependencies(install_layout_test roost roostd claude-adapter codex-adapter
    notifications-backend notifications_library sessions_qml logs_qml chat_qml
    artifacts_qml)
# The manifest of the install in the build directory, shared with sdk_install_test.
set_tests_properties(install_layout_test PROPERTIES RESOURCE_LOCK install_build_dir)

# `roost --smoke-sessions` as a process: the real roostd with the built-in
# plugins behind a fake `claude`; a sessions plugin without its QML module and
# a claude with no sessions must fail it.
roost_add_qt_test(smoke_sessions_test roost/smoke_sessions_test.cpp roost_test_helpers RoostSdk::sdk)
target_compile_definitions(smoke_sessions_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    ROOST_PATH="$<TARGET_FILE:roost>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>"
    SDK_HOST_FIXTURES_DIR="${CMAKE_CURRENT_BINARY_DIR}/sdk_host"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(smoke_sessions_test roostd roost claude-adapter sessions_qml
    notifications-backend notifications_library fixture_backend
    sdk_host_fixture_other_minor)

# roost.log, the log of the window: the lines, rotation, an unopenable file,
# writers at once; temporary directories only.
roost_add_qt_test(window_log_test roost/window_log_test.cpp
    roost_app roost_qml_api roost_terminal)
# Two writer threads, std only.
set_tests_properties(window_log_test PROPERTIES LABELS "threads;threads_std")

# The icon of the window: the compiled-in PNGs, 16 to 512 pixels, and that
# InstallWindowIcon sets them on the application.
roost_add_qt_test(window_icon_test roost/window_icon_test.cpp roost_app)

# The window starts roostd when nobody listens on the socket: the launcher with
# a real Api and the real roostd (detached; the test stops it by its lock).
roost_add_qt_test(daemon_launcher_test roost/daemon_launcher_test.cpp
    roost_app roost_api roost_test_helpers)
target_compile_definitions(daemon_launcher_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    DETACHING_WINDOW_PATH="$<TARGET_FILE:detaching_window>")
# The window as far as roostd goes: it starts it and exits.
add_executable(detaching_window helpers/detaching_window.cpp)
target_link_libraries(detaching_window PRIVATE roost_app roost_test_helpers)
add_dependencies(daemon_launcher_test roostd detaching_window)

# The environment of the roostd that the window starts from the desktop: the
# login shell (a fake $SHELL script, never the user's) read asynchronously, the
# bundle variables stripped, and the real roostd finding a fake `claude` only
# through the login PATH.
roost_add_qt_test(login_environment_test roost/login_environment_test.cpp
    roost_app roost_api roost_test_helpers)
target_compile_definitions(login_environment_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(login_environment_test roostd claude-adapter)

# The same as a process: `roost --smoke-sessions` with no roostd running starts
# one that outlives the window and that the next window finds.
roost_add_qt_test(window_spawn_test roost/window_spawn_test.cpp roost_test_helpers)
target_compile_definitions(window_spawn_test PRIVATE
    ROOST_PATH="$<TARGET_FILE:roost>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
add_dependencies(window_spawn_test roostd roost claude-adapter sessions_qml)

# The banner "Starting roostd…" of the shell while the launcher has a start in
# flight, and none for a refusal.
roost_add_qt_test(shell_starting_test roost/shell_starting_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(shell_starting_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>")
add_dependencies(shell_starting_test roostd)

# The Restart roostd button of the banner on VersionMismatch: the old roostd (a
# helper that holds the lock like roostd) gets SIGTERM only on the click and
# only if the lock is roostd's of this host; then the real roostd is started.
roost_add_qt_test(daemon_restart_test roost/daemon_restart_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(daemon_restart_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    REFUSING_DAEMON_PATH="$<TARGET_FILE:refusing_daemon>")
add_dependencies(daemon_restart_test roostd refusing_daemon)

# The callout of the Plugins page for a switch that waits for roostd, and its
# Restart roostd button: the real window, launcher and roostd, in a temporary
# tree; the roostd that is stopped is the one the test started.
roost_add_qt_test(plugins_restart_test roost/plugins_restart_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(plugins_restart_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>")
add_dependencies(plugins_restart_test roostd)

# A plugin directory added or removed while the window runs: roostd rescans
# (plugins.reload, plugins.changed), the window reads the list again; the
# palette commands Reload plugins and Restart roostd. Real window, launcher and
# roostd, in a temporary tree.
roost_add_qt_test(plugins_live_reload_test roost/plugins_live_reload_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(plugins_live_reload_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>")
add_dependencies(plugins_live_reload_test roostd)

# The bug report: the zip writer with the system's unzip, then the dialog of the
# window (toolbar button or Help menu, shortcut, Create) in Main.qml, offscreen; no roostd.
roost_add_qt_test(bug_report_test roost/bug_report_test.cpp roost_app)
roost_add_qt_test(bug_report_dialog_test roost/bug_report_dialog_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)

# The "About roost" window of Main.qml: the command and the toolbar button (the
# menu item on macOS) open it, the version lines, Copy, Escape; no roostd.
roost_add_qt_test(about_window_test roost/about_window_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)

# The shared Icon (Icon.qml): the raster per device pixel at every size, the colour.
roost_add_qt_test(icon_test roost/icon_test.cpp
    roost_app roost_shell roost_qml_api roost_qml_apiplugin roost_test_helpers Qt6::Qml Qt6::Quick)

# The shared buttons (RoostButton.qml, RoostIconButton.qml): accessibility, the
# tooltip of a picture button, the pointer, the keyboard.
roost_add_qt_test(shared_button_test roost/shared_button_test.cpp
    roost_app roost_shell roost_qml_api roost_qml_apiplugin roost_test_helpers Qt6::Qml Qt6::Quick)

# The shared form controls (RoostSwitch, RoostCheckBox, RoostField,
# RoostComboBox, RoostMenu, MenuRow): accessibility, the keyboard, the tokens of
# the states, the height an owner binds.
roost_add_qt_test(shared_form_controls_test roost/shared_form_controls_test.cpp
    roost_app roost_shell roost_qml_api roost_qml_apiplugin roost_test_helpers Qt6::Qml Qt6::Quick)

# The icon of the lists button is rasterised per device pixel (ListsToggle.qml).
roost_add_qt_test(lists_toggle_test roost/lists_toggle_test.cpp
    roost_app roost_shell roost_qml_api roost_qml_apiplugin roost_test_helpers Qt6::Qml Qt6::Quick)

# The settings window: the general section, the page of a fixture plugin and the
# keys, against the real roostd.
roost_add_qt_test(settings_window_test roost/settings_window_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(settings_window_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(settings_window_test roostd fixture_backend claude-adapter
    sessions_qml chat_qml)

# The status bar at the bottom of the window and `contributes.statusItems`:
# fixture plugins in the plugins directory of the real roostd, the real window.
roost_add_qt_test(status_bar_test roost/status_bar_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(status_bar_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>")
add_dependencies(status_bar_test roostd)

# The bottom area of the window, `contributes.bottomPanels` and
# `Roost.bottomPanel`: fixture plugins in the plugins directory of the real
# roostd, the real window.
roost_add_qt_test(bottom_panel_test roost/bottom_panel_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(bottom_panel_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>")
add_dependencies(bottom_panel_test roostd)

# The state of the bottom area in layout.json: kept across a restart, read
# from an old or a malformed document, restored when its plugin loads late.
roost_add_qt_test(bottom_panel_state_test roost/bottom_panel_state_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_terminal_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(bottom_panel_state_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>")
add_dependencies(bottom_panel_state_test roostd)

# The built-in plugins with `window.preload`: the window loads them before
# roostd answers; the real window, then the real roostd on its socket.
roost_add_qt_test(plugin_preload_test roost/plugin_preload_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(plugin_preload_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>")
add_dependencies(plugin_preload_test roostd)

# The panel, the status item and the key of the log plugin: the built plugin
# and its module RoostLogs in the real window against the real roostd, over log
# files in a temporary directory. The reader runs in a thread of its own and
# hands batches over Qt's queue (so `threads`, not `threads_std`).
roost_add_qt_test(log_panel_test roost/log_panel_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(log_panel_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    LOGS_PLUGIN_DIR="${PROJECT_BINARY_DIR}/roost-plugins/logs")
add_dependencies(log_panel_test roostd logs_qml)
set_tests_properties(log_panel_test PROPERTIES LABELS threads)

# The settings page of the notifications plugin: the real plugin (page and
# backend) and the real window against the real roostd.
roost_add_qt_test(notifications_settings_test roost/notifications_settings_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(notifications_settings_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    NOTIFICATIONS_PLUGIN_DIR="${PROJECT_BINARY_DIR}/roost-plugins/notifications")
add_dependencies(notifications_settings_test roostd notifications-backend
    notifications_library)

# The setting of the focus ring colour: Base, Contrast and Custom change the
# `focus` token of every window, a colour that is too light is refused, and the
# choice survives a restart; the settings window and the real roostd.
roost_add_qt_test(focus_color_settings_test roost/focus_color_settings_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(focus_color_settings_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>")
add_dependencies(focus_color_settings_test roostd)

# settings.macosOptionAsAlt: the box of the settings window writes the key, the
# theme of every window follows it, a value that is not a mode is a problem.
roost_add_qt_test(option_as_alt_settings_test
    roost/option_as_alt_settings_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(option_as_alt_settings_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>")
add_dependencies(option_as_alt_settings_test roostd)

# The keymap table against key presses in a real window: the matcher, with the
# real roostd and the fixture backend behind the commands.
roost_add_qt_test(keymap_match_test roost/keymap_match_test.cpp roost_app
    roost_qml_api roost_qml_apiplugin roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(keymap_match_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FIXTURE_BACKEND_PATH="$<TARGET_FILE:fixture_backend>")
add_dependencies(keymap_match_test roostd fixture_backend)
set_tests_properties(keymap_match_test PROPERTIES LABELS "threads")

# The Controls style of the window is Fusion and the palette of the window is
# the theme's: a Button of the banner and the bug report dialog, painted.
roost_add_qt_test(controls_style_test roost/controls_style_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_helpers Qt6::Qml Qt6::Quick)

# The layout model: the default tree, round trip, repair of broken documents;
# pure data, no plugins or window.
roost_add_qt_test(layout_model_test roost/layout_model_test.cpp roost_app)

# The installer of an update on macOS: the swap of a bundle for the one in a
# .dmg, on fixture bundles in a temporary directory (design.md §17).
roost_add_qt_test(update_install_test roost/update_install_test.cpp roost_qml_api)

# The installer of an update on Linux: the AppImage replaced and the new one
# started, on fake files in a temporary directory (design.md §17).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    roost_add_qt_test(update_install_appimage_test roost/update_install_appimage_test.cpp
        roost_qml_api roost_test_helpers)
endif()

# The check for a newer release: the real window and roostd against a canned
# server of the loopback (design.md §17).
roost_add_qt_test(updates_test roost/updates_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_release_server roost_test_helpers
    Qt6::Qml Qt6::Quick)
target_compile_definitions(updates_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(updates_test roostd fake_tui claude-adapter sessions_qml)

# The check of the layout of the settings window and of the update strip of the
# main window, at the widths a window can have: no text squeezed or cut off, no
# item out of the window, no row of items on top of each other.
roost_add_qt_test(layout_check_test roost/layout_check_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_release_server roost_test_layout_check
    roost_test_helpers Qt6::Qml Qt6::Quick)
target_compile_definitions(layout_check_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(layout_check_test roostd fake_tui claude-adapter sessions_qml
    logs_qml)

# The same check on the About window, the dialogs, the popups, the palette, the
# lists of the combo boxes and the page of a plugin in the settings window.
roost_add_qt_test(layout_check_dialogs_test roost/layout_check_dialogs_test.cpp
    roost_app roost_shell roost_shellplugin roost_qml_api roost_qml_apiplugin
    roost_test_sessions_window roost_test_layout_check roost_test_helpers
    Qt6::Qml Qt6::Quick)
target_compile_definitions(layout_check_dialogs_test PRIVATE
    ROOSTD_PATH="$<TARGET_FILE:roostd>"
    FAKE_TUI_PATH="$<TARGET_FILE:fake_tui>"
    FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    ROOST_PLUGINS_DIR="${PROJECT_BINARY_DIR}/roost-plugins")
add_dependencies(layout_check_dialogs_test roostd fake_tui claude-adapter
    sessions_qml logs_qml)

# The plugin logs: the reader of roost.log and roostd.log and the model over it,
# on real files in temporary directories. The fixture is the lines of the log
# format, the files and the reader in its thread.
add_library(roost_test_logs_fixture STATIC plugins/logs_fixture.cpp)
target_include_directories(roost_test_logs_fixture PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(roost_test_logs_fixture PUBLIC logs_lib roost_core Qt6::Test)

# The plugin's parser of a line against FormatLogLine, the real formatter.
roost_add_qt_test(logs_parse_test plugins/logs_parse_test.cpp roost_test_logs_fixture)

# The reader on real files: the first batch up to the ring across `.1`,
# appends, rotation, truncation, hidden and the start over, one batch in flight.
roost_add_qt_test(logs_reader_test plugins/logs_reader_test.cpp roost_test_logs_fixture)

# The model: lazy start, roles, the ring, the filters, the start over.
roost_add_qt_test(logs_model_test plugins/logs_model_test.cpp roost_test_logs_fixture)

# The built plugin as the window gets it: its manifest through the real
# LoadManifest, and the module RoostLogs loaded from the plugin directory (the
# test does not link the library of the model: the module has its own copy).
roost_add_qt_test(logs_module_test plugins/logs_module_test.cpp
    roostd_lib Qt6::Qml)
target_compile_definitions(logs_module_test PRIVATE
    LOGS_PLUGIN_DIR="${PROJECT_BINARY_DIR}/roost-plugins/logs"
    LOGS_QML_IMPORT_PATH="${PROJECT_BINARY_DIR}/roost-plugins/logs/qml")
add_dependencies(logs_module_test logs_qml)

# The reader runs in a thread of its own and hands batches to the model through
# queued signals (Qt's queue, so not threads_std).
set_tests_properties(logs_reader_test logs_model_test PROPERTIES LABELS threads)

# The colours of the code blocks of the chat: Prism in a QJSEngine, a
# QTextDocument of real markdown, no QML engine.
roost_add_qt_test(chat_highlight_test plugins/chat_highlight_test.cpp
    roost_plugin_markdown)
# The engine runs in a QThread of its own and the watchdog interrupts it from
# another; the jobs and spans cross by queued calls. `threads`, not
# `threads_std`: the exchange goes through QJSEngine, which is Qt.
set_tests_properties(chat_highlight_test PROPERTIES LABELS threads)

# The quote of a range of a message: QTextDocument of real markdown and html.
roost_add_qt_test(chat_quote_test plugins/chat_quote_test.cpp roost_plugin_markdown)

# The HTML of a message as the panel gets it: the built module RoostChat loaded
# from the plugin directory.
roost_add_qt_test(chat_markdown_test plugins/chat_markdown_test.cpp Qt6::Qml Qt6::Gui)
target_compile_definitions(chat_markdown_test PRIVATE
    CHAT_QML_IMPORT_PATH="${PROJECT_BINARY_DIR}/roost-plugins/chat/qml"
    EXPECTED_HTML="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/chat_markdown/sample.html")
add_dependencies(chat_markdown_test chat_qml)
# The colours of code come from a thread of their own (AsyncHighlighter).
set_tests_properties(chat_markdown_test PROPERTIES LABELS threads)

# The model of the chat (plugins/chat) on the event sequences of
# tests/fixtures/chat, in plain C++ with no QML engine.
roost_add_qt_test(chat_model_test plugins/chat_model_test.cpp chat_model_lib)
target_compile_definitions(chat_model_test PRIVATE
    CHAT_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/chat")
