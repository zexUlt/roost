# The plugins of fixture links_framework; the gate runs after all of them. A
# system framework is a library of the OS, as it is for a third-party plugin.
# CMake keeps `-framework Name` unquoted as two items and quoted as one.
add_library(plugin_a INTERFACE)
target_link_libraries(plugin_a INTERFACE Qt6::Core -framework Foundation)

add_library(plugin_b INTERFACE)
target_link_libraries(plugin_b INTERFACE "-framework UserNotifications")

roost_check_plugin_links(${CMAKE_CURRENT_SOURCE_DIR})
