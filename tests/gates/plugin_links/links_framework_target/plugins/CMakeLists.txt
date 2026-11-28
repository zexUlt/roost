# The plugins of fixture links_framework_target; the gate runs after all of
# them. The item after `-framework` is a framework name only if it is not a
# target: CMake resolves a target there and its usage requirements reach the
# plugin.
add_library(plugin_a INTERFACE)
target_link_libraries(plugin_a INTERFACE Qt6::Core -framework roost_core)

roost_check_plugin_links(${CMAKE_CURRENT_SOURCE_DIR})
