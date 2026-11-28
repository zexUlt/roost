cmake_minimum_required(VERSION 3.25)
project(plugin_gate_fixture LANGUAGES NONE)

# Stand-ins: no Qt and no compiler are needed to run the gate. roost_sdk_host
# (src/sdk_host) is the window's side of the SDK, not the SDK.
add_library(Qt6::Core INTERFACE IMPORTED)
add_library(roost_sdk INTERFACE)
add_library(RoostSdk::sdk ALIAS roost_sdk)
add_library(roost_sdk_host INTERFACE)

include(${ROOST_GATE_MODULE})
add_subdirectory(plugins)
