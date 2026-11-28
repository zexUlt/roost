# The window's side of the C SDK (05-plugins.md, "Нативные плагины"): loads the
# native library of a plugin through QLibrary, checks the handshake and gives
# the plugin its roost_host. Window only; Qt Core, no GUI.
add_library(roost_sdk_host STATIC
    native_library.cpp
    native_plugins.cpp
    plugin_host.cpp
)

target_link_libraries(roost_sdk_host PUBLIC roost_api RoostSdk::sdk Qt6::Core)
