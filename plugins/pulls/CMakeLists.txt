# The pulls plugin: the pull request of the branch a session works in.
# build/<preset>/roost-plugins/pulls holds plugin.json and backend/pulls-backend;
# the marks are drawn by the QML of the sessions and terminal plugins.
set(ROOST_PULLS_PLUGIN_DIR ${ROOST_PLUGINS_OUTPUT_DIR}/pulls)

# Everything of the backend but main(), so that tests drive the real thing.
add_library(pulls_backend_lib STATIC
    backend/program_run.cpp
    backend/pull_info.cpp
    backend/pulls.cpp
)
target_include_directories(pulls_backend_lib PUBLIC ${PROJECT_SOURCE_DIR}/plugins)
target_link_libraries(pulls_backend_lib PUBLIC roost_plugin_backend)

qt_add_executable(pulls-backend backend/main.cpp)
target_link_libraries(pulls-backend PRIVATE pulls_backend_lib Qt6::Core)
set_target_properties(pulls-backend PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${ROOST_PULLS_PLUGIN_DIR}/backend)

configure_file(plugin.json ${ROOST_PULLS_PLUGIN_DIR}/plugin.json COPYONLY)

install(FILES plugin.json DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/pulls
    COMPONENT roost)
roost_install_plugin_binary(pulls pulls-backend backend)
