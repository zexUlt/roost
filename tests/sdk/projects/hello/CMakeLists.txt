# A plugin outside the tree, as an author writes it: C only, against an
# installed SDK (tests/sdk/sdk_install_test.cpp builds it).
cmake_minimum_required(VERSION 3.25)
project(hello LANGUAGES C)

# The test sets it to 0.2 to see the configure fail.
set(HELLO_SDK_VERSION 0.1 CACHE STRING "The SDK version to ask for")
find_package(RoostSdk ${HELLO_SDK_VERSION} REQUIRED)

roost_add_plugin(hello_plugin ID hello VERSION 1.2.3 SOURCES hello.c)
