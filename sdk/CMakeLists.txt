# The SDK of native plugins: the C header roost/plugin.h and its CMake package
# (cmake/). Header only, so it needs no compiler, no Qt and no zig: `cmake -S
# sdk` works on its own, and so does add_subdirectory(sdk) from the root
# CMakeLists.txt.
cmake_minimum_required(VERSION 3.25)

# One source for the version: the macros of the header.
file(STRINGS include/roost/plugin.h _roost_sdk_version_lines
    REGEX "^#define ROOST_SDK_VERSION_(MAJOR|MINOR) [0-9]+$")
foreach(_line IN LISTS _roost_sdk_version_lines)
    if(_line MATCHES "ROOST_SDK_VERSION_(MAJOR|MINOR) ([0-9]+)$")
        set(_roost_sdk_${CMAKE_MATCH_1} ${CMAKE_MATCH_2})
    endif()
endforeach()
if(NOT DEFINED _roost_sdk_MAJOR OR NOT DEFINED _roost_sdk_MINOR)
    message(FATAL_ERROR "The version of the SDK is not in include/roost/plugin.h.")
endif()

project(RoostSdk
    VERSION ${_roost_sdk_MAJOR}.${_roost_sdk_MINOR}
    DESCRIPTION "C ABI of roost native plugins"
    LANGUAGES NONE
)

add_library(roost_sdk INTERFACE)
add_library(RoostSdk::sdk ALIAS roost_sdk)
target_include_directories(roost_sdk INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
# The version travels with the target: roost_add_plugin writes it to plugin.json.
set_target_properties(roost_sdk PROPERTIES EXPORT_NAME sdk
    ROOST_SDK_VERSION ${PROJECT_VERSION}
    EXPORT_PROPERTIES ROOST_SDK_VERSION)

include(cmake/RoostSdkFunctions.cmake)
include(cmake/RoostSdkPackage.cmake)
