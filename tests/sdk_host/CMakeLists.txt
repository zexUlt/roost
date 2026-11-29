# The plugins native_library_test loads, laid out the way roost_add_plugin does
# (<id>/plugin.json, <id>/lib/lib<id>.dylib|.so), under the binary directory
# of this one. C sources that see roost/plugin.h and nothing else.
# Plain C libraries: nothing to moc.
set(CMAKE_AUTOMOC OFF)
if(APPLE)
    set(ROOST_SDK_HOST_SUFFIX .dylib)
else()
    set(ROOST_SDK_HOST_SUFFIX .so)
endif()
set(manifest ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/plugin.json.in)
# The fixtures are installed into a component no package installs
# (roost-test-fixtures), so that no package carries a test library.
set(fixture_component roost-test-fixtures)

# One source, two ids: the same exported names in two images.
roost_add_plugin(sdk_host_fixture_ok ID ok VERSION 1.0.0
    SOURCES fixtures/ok.c MANIFEST ${manifest}
    COMPONENT ${fixture_component})
roost_add_plugin(sdk_host_fixture_twin ID twin VERSION 1.0.0
    SOURCES fixtures/ok.c MANIFEST ${manifest}
    COMPONENT ${fixture_component})
# A library that links Qt 6.8, as far as its query says.
roost_add_plugin(sdk_host_fixture_qt68 ID qt68 VERSION 1.0.0
    SOURCES fixtures/ok.c MANIFEST ${manifest}
    COMPONENT ${fixture_component})
target_compile_definitions(sdk_host_fixture_qt68 PRIVATE
    ROOST_PLUGIN_QT_VERSION="6.8")
# Answers of query that are broken in one field.
roost_add_plugin(sdk_host_fixture_tiny_info ID tiny_info VERSION 1.0.0
    SOURCES fixtures/info.c MANIFEST ${manifest}
    COMPONENT ${fixture_component})
target_compile_definitions(sdk_host_fixture_tiny_info PRIVATE
    INFO_TINY)
roost_add_plugin(sdk_host_fixture_old_info ID old_info VERSION 1.0.0
    SOURCES fixtures/info.c MANIFEST ${manifest}
    COMPONENT ${fixture_component})
target_compile_definitions(sdk_host_fixture_old_info PRIVATE
    INFO_OLD)
roost_add_plugin(sdk_host_fixture_no_id ID no_id VERSION 1.0.0
    SOURCES fixtures/info.c MANIFEST ${manifest}
    COMPONENT ${fixture_component})
target_compile_definitions(sdk_host_fixture_no_id PRIVATE
    INFO_NO_ID)
roost_add_plugin(sdk_host_fixture_bad_encoding ID bad_encoding VERSION 1.0.0
    SOURCES fixtures/info.c MANIFEST ${manifest}
    COMPONENT ${fixture_component})
target_compile_definitions(sdk_host_fixture_bad_encoding PRIVATE
    INFO_ENCODING=2)
# An undefined function in init. The linker of macOS refuses it by default.
roost_add_plugin(sdk_host_fixture_undefined_symbol ID undefined_symbol
    VERSION 1.0.0 SOURCES fixtures/undefined_symbol.c MANIFEST ${manifest}
    COMPONENT ${fixture_component})
if(APPLE)
    target_link_options(sdk_host_fixture_undefined_symbol PRIVATE
        -undefined dynamic_lookup)
endif()
# Without roost_add_plugin: its list of exports names roost_plugin_query, which
# the linker of macOS refuses to export from a library that lacks it.
add_library(sdk_host_fixture_no_query MODULE fixtures/no_query.c)
target_link_libraries(sdk_host_fixture_no_query PRIVATE RoostSdk::sdk)
set_target_properties(sdk_host_fixture_no_query PROPERTIES
    C_VISIBILITY_PRESET hidden PREFIX "" SUFFIX ${ROOST_SDK_HOST_SUFFIX}
    OUTPUT_NAME libno_query
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/no_query/lib)
configure_file(${manifest} ${CMAKE_CURRENT_BINARY_DIR}/no_query/plugin.json
    COPYONLY)
roost_add_plugin(sdk_host_fixture_other_id ID other_id VERSION 1.0.0
    SOURCES fixtures/other_id.c MANIFEST ${manifest}
    COMPONENT ${fixture_component})
roost_add_plugin(sdk_host_fixture_other_minor ID other_minor VERSION 1.0.0
    SOURCES fixtures/other_minor.c MANIFEST ${manifest}
    COMPONENT ${fixture_component})
# The static initializer writes a file (ROOST_FIXTURE_LOADED_FILE) when the
# library is loaded.
roost_add_plugin(sdk_host_fixture_static_init ID static_init VERSION 1.0.0
    SOURCES fixtures/static_init.c MANIFEST ${manifest}
    COMPONENT ${fixture_component})
roost_add_plugin(sdk_host_fixture_closing ID closing VERSION 1.0.0
    SOURCES fixtures/closing.c MANIFEST ${manifest}
    COMPONENT ${fixture_component})
roost_add_plugin(sdk_host_fixture_init_fails ID init_fails VERSION 1.0.0
    SOURCES fixtures/init_fails.c MANIFEST ${manifest}
    COMPONENT ${fixture_component})

# init asks for a call and a queued function, then refuses.
roost_add_plugin(sdk_host_fixture_init_pending ID init_pending VERSION 1.0.0
    SOURCES fixtures/init_pending.c MANIFEST ${manifest}
    COMPONENT ${fixture_component})

# The plugin on the C++ wrapper (sdk/include/roost/plugin.hpp), and the same
# source with a constructor that throws.
find_package(Threads REQUIRED)
roost_add_plugin(sdk_host_fixture_cpp_ok ID cpp_ok VERSION 1.0.0
    SOURCES fixtures/cpp_ok.cpp MANIFEST ${manifest}
    COMPONENT ${fixture_component})
roost_add_plugin(sdk_host_fixture_cpp_throws ID cpp_throws VERSION 1.0.0
    SOURCES fixtures/cpp_ok.cpp MANIFEST ${manifest}
    COMPONENT ${fixture_component})
target_compile_definitions(sdk_host_fixture_cpp_throws PRIVATE CPP_THROWS)
# ... and one that throws after it has made a call and queued a function.
roost_add_plugin(sdk_host_fixture_cpp_throws_after_call
    ID cpp_throws_after_call VERSION 1.0.0
    SOURCES fixtures/cpp_ok.cpp MANIFEST ${manifest}
    COMPONENT ${fixture_component})
target_compile_definitions(sdk_host_fixture_cpp_throws_after_call PRIVATE
    CPP_THROWS_AFTER_CALL)
# Where the shared runtime of the sanitizers lives, when UBSan is on.
set(ROOST_UBSAN_SHARED_RUNTIME OFF)
if(CMAKE_CXX_FLAGS MATCHES "-fsanitize=[a-z,]*undefined")
    execute_process(COMMAND ${CMAKE_CXX_COMPILER} -print-resource-dir
        OUTPUT_VARIABLE _resource_dir OUTPUT_STRIP_TRAILING_WHITESPACE)
    set(ROOST_CLANG_RT_DIR ${_resource_dir}/lib/linux)
    set(ROOST_UBSAN_SHARED_RUNTIME ON)
endif()
foreach(_cpp sdk_host_fixture_cpp_ok sdk_host_fixture_cpp_throws
        sdk_host_fixture_cpp_throws_after_call)
    target_link_libraries(${_cpp} PRIVATE roost::compile_options
        Threads::Threads)
    if(ROOST_UBSAN_SHARED_RUNTIME)
        # The runtime of UBSan is linked into executables only, so a module
        # with its checks has an undefined __ubsan_handle_*. It links the
        # shared runtime itself (the flags of the preset name ASan too, and
        # the executables already carry that one).
        target_link_options(${_cpp} PRIVATE -fno-sanitize=address
            -fsanitize=undefined -shared-libsan
            "LINKER:-rpath,${ROOST_CLANG_RT_DIR}")
    endif()
    target_compile_options(${_cpp} PRIVATE -Werror)
endforeach()

# The dependency lives in a directory of its own and the plugin gets no rpath
# to it, so the loader cannot find it: dlopen fails with the name of the file.
add_library(sdk_host_missing_dependency SHARED fixtures/missing_dep_helper.c)
set_target_properties(sdk_host_missing_dependency PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/missing_dependency
    OUTPUT_NAME roost_sdk_host_missing_dependency)
roost_add_plugin(sdk_host_fixture_missing_dep ID missing_dep VERSION 1.0.0
    SOURCES fixtures/missing_dep.c MANIFEST ${manifest}
    COMPONENT ${fixture_component})
target_link_libraries(sdk_host_fixture_missing_dep PRIVATE
    sdk_host_missing_dependency)
set_target_properties(sdk_host_fixture_missing_dep PROPERTIES
    SKIP_BUILD_RPATH ON)
