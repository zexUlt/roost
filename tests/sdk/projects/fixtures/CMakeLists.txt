# Native plugins outside the tree, as authors write them: C only, against an
# installed SDK. One is good; the others are each wrong in one way that roostd
# or the window must refuse (tests/sdk/sdk_out_of_tree_test.cpp builds and
# loads them).
cmake_minimum_required(VERSION 3.25)
project(native_fixtures LANGUAGES C)

find_package(RoostSdk 0.1 REQUIRED)

# The Qt version a manifest asks for that is newer than the Qt of roost; the
# test sets it.
set(FIXTURES_NEWER_QT "99.0" CACHE STRING "A native.qt newer than roost's Qt")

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
fixtures_set_native(native-major sdk "1.0")
roost_add_plugin(native_minor ID native-minor VERSION 1.0.0 SOURCES ok.c)
fixtures_set_native(native-minor sdk "0.2")
roost_add_plugin(native_qt ID native-qt VERSION 1.0.0 SOURCES ok.c)
fixtures_set_native(native-qt qt "${FIXTURES_NEWER_QT}")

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
