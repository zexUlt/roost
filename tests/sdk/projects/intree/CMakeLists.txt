# A plugin in a tree that takes the SDK by add_subdirectory (the way roost does
# it for the built-in plugins), not by find_package (tests/sdk/sdk_install_test.cpp
# builds it). The sources and the manifest are the ones of projects/hello.
cmake_minimum_required(VERSION 3.25)
project(intree LANGUAGES C)

set(INTREE_SDK_SOURCE_DIR "" CACHE PATH "The sdk directory of the repository")
add_subdirectory(${INTREE_SDK_SOURCE_DIR} sdk)

# A find_package(RoostSdk) of something else after that must find the target
# and not define it twice.
set(INTREE_SDK_PREFIX "" CACHE PATH "The prefix the SDK is installed in")
find_package(RoostSdk REQUIRED CONFIG PATHS ${INTREE_SDK_PREFIX}
    NO_DEFAULT_PATH)

roost_add_plugin(intree_plugin ID intree VERSION 4.5.6
    SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/../hello/hello.c
    MANIFEST ${CMAKE_CURRENT_SOURCE_DIR}/../hello/plugin.json.in)
