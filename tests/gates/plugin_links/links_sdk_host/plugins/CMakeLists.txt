# The plugins of fixture links_sdk_host; the gate runs after all of them.
add_library(plugin_a INTERFACE)
target_link_libraries(plugin_a INTERFACE Qt6::Core RoostSdk::sdk roost_sdk_host)

roost_check_plugin_links(${CMAKE_CURRENT_SOURCE_DIR})
