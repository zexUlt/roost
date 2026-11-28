# Native plugins outside the tree, as authors write them: C, and one C++ on
# roost/plugin.hpp, against an installed SDK. One is good; the others are each wrong in one way that roostd
# or the window must refuse (tests/sdk/sdk_out_of_tree_test.cpp builds and
# loads them).
cmake_minimum_required(VERSION 3.25)
project(native_fixtures LANGUAGES C CXX)

# roost/plugin.hpp needs C++17; the author asks for it, as for any C++ project.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(RoostSdk 0.1 REQUIRED)

# What the manifests ask for that this roost cannot give; the test sets them
# from the versions it is built with.
set(FIXTURES_OTHER_MAJOR_SDK "" CACHE STRING "A native.sdk of another major")
set(FIXTURES_NEWER_MINOR_SDK "" CACHE STRING "A native.sdk of a newer minor")
set(FIXTURES_NEWER_QT "" CACHE STRING "A native.qt newer than roost's Qt")
foreach(_name FIXTURES_OTHER_MAJOR_SDK FIXTURES_NEWER_MINOR_SDK FIXTURES_NEWER_QT)
    if(NOT ${_name})
        message(FATAL_ERROR "${_name} is not set")
    endif()
endforeach()

# Sets a key of "native" in the plugin.json that roost_add_plugin wrote: the
# manifest says what the library does not.
function(fixtures_set_native id key value)
    set(path ${CMAKE_CURRENT_BINARY_DIR}/${id}/plugin.json)
    file(READ ${path} manifest)
    string(JSON manifest SET "${manifest}" native ${key} "\"${value}\"")
    file(WRITE ${path} "${manifest}\n")
endfunction()

# The library is right, the manifest is not.
roost_add_plugin(native_ok ID native-ok VERSION 1.0.0 SOURCES ok.c)
roost_add_plugin(native_major ID native-major VERSION 1.0.0 SOURCES ok.c)
fixtures_set_native(native-major sdk "${FIXTURES_OTHER_MAJOR_SDK}")
roost_add_plugin(native_minor ID native-minor VERSION 1.0.0 SOURCES ok.c)
fixtures_set_native(native-minor sdk "${FIXTURES_NEWER_MINOR_SDK}")
roost_add_plugin(native_qt ID native-qt VERSION 1.0.0 SOURCES ok.c)
fixtures_set_native(native-qt qt "${FIXTURES_NEWER_QT}")

# A plugin on the C++ wrapper: the header has to build with the compiler and
# the standard library the test passes.
roost_add_plugin(native_cpp ID native-cpp VERSION 1.0.0 SOURCES cpp.cpp)

# The manifest is right, the library is not.
roost_add_plugin(native_lies ID native-lies VERSION 1.0.0 SOURCES lies.c)

# Without roost_add_plugin: its list of exports names roost_plugin_query, which
# the linker of macOS refuses to export from a library that lacks it. The
# layout is the one roost_add_plugin makes.
if(APPLE)
    set(_suffix .dylib)
else()
    set(_suffix .so)
endif()
add_library(native_nosym MODULE nosym.c)
target_link_libraries(native_nosym PRIVATE RoostSdk::sdk)
set_target_properties(native_nosym PROPERTIES
    C_VISIBILITY_PRESET hidden PREFIX "" SUFFIX ${_suffix}
    OUTPUT_NAME libnative-nosym
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/native-nosym/lib)
get_target_property(_sdk_version RoostSdk::sdk ROOST_SDK_VERSION)
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/native-nosym/plugin.json
    "{\"id\":\"native-nosym\",\"version\":\"1.0.0\",\"api\":\"0\","
    "\"contributes\":{},\"native\":{\"library\":\"lib/libnative-nosym\","
    "\"sdk\":\"${_sdk_version}\"}}\n")
install(DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/native-nosym/
    DESTINATION roost-plugins/native-nosym COMPONENT roost-plugin)
