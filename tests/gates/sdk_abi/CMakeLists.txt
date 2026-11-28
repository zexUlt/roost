# One fixture of tools/check_sdk_abi.sh: -DFIXTURE=<base|middle|appended>
# builds <fixture>/abi_surface.c the way sdk/CMakeLists.txt builds the SDK
# surface.
cmake_minimum_required(VERSION 3.25)
project(SdkAbiFixture LANGUAGES C)
add_library(roost_sdk_abi SHARED ${FIXTURE}/abi_surface.c)
target_compile_options(roost_sdk_abi PRIVATE -g -Og)
