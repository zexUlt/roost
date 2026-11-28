# The plugins of fixture links_sdk; the gate runs after all of them. What
# roost_add_plugin gives a plugin: the SDK by its alias, with Qt.
add_library(plugin_a INTERFACE)
target_link_libraries(plugin_a INTERFACE Qt6::Core RoostSdk::sdk)

# The same by the name of the target, and as a plain LINK_LIBRARIES item.
add_library(plugin_b INTERFACE)
target_link_libraries(plugin_b INTERFACE roost_sdk)

roost_check_plugin_links(${CMAKE_CURRENT_SOURCE_DIR})
