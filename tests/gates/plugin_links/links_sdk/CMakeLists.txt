cmake_minimum_required(VERSION 3.25)
project(plugin_gate_fixture LANGUAGES NONE)

# Stand-ins: no Qt and no compiler are needed to run the gate. The SDK is
# defined as sdk/CMakeLists.txt does, a target and its alias.
add_library(Qt6::Core INTERFACE IMPORTED)
add_library(roost_sdk INTERFACE)
add_library(RoostSdk::sdk ALIAS roost_sdk)

include(${ROOST_GATE_MODULE})
add_subdirectory(plugins)
