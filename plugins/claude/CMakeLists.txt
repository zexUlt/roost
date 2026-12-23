# The Claude adapter (design.md §7): build/<preset>/roost-plugins/claude holds
# plugin.json and backend/claude-adapter.
set(ROOST_CLAUDE_PLUGIN_DIR ${ROOST_PLUGINS_OUTPUT_DIR}/claude)

# Everything of the adapter but main(), so that tests drive the real thing.
add_library(claude_adapter_lib STATIC
    backend/acp_reader.cpp
    backend/quota_status.cpp
    backend/adapter.cpp
    backend/agents.cpp
    backend/background_work.cpp
    backend/chat_dialogs.cpp
    backend/chat_items.cpp
    backend/chat_runtime.cpp
    backend/chat_sessions.cpp
    backend/claude_run.cpp
    backend/files_sessions.cpp
    backend/queued_prompts.cpp
    backend/session_files.cpp
    backend/slash_commands.cpp
    backend/status_line.cpp
    backend/status_relay.cpp
    backend/turn_limits.cpp
)
target_include_directories(claude_adapter_lib PUBLIC ${PROJECT_SOURCE_DIR}/plugins)
target_link_libraries(claude_adapter_lib PUBLIC roost_plugin_backend Qt6::Network)

qt_add_executable(claude-adapter backend/main.cpp)
target_link_libraries(claude-adapter PRIVATE claude_adapter_lib Qt6::Core)
set_target_properties(claude-adapter PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${ROOST_CLAUDE_PLUGIN_DIR}/backend)

configure_file(plugin.json ${ROOST_CLAUDE_PLUGIN_DIR}/plugin.json COPYONLY)
# The pinned archive of the chat adapter, beside the binary that reads it.
configure_file(backend/claude-acp.json
    ${ROOST_CLAUDE_PLUGIN_DIR}/backend/claude-acp.json COPYONLY)

install(FILES plugin.json DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/claude
    COMPONENT roost)
install(FILES backend/claude-acp.json
    DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/claude/backend COMPONENT roost)
roost_install_plugin_binary(claude claude-adapter backend)

# The marketplace of that plugin; the adapter copies it, with the path of the
# helper, to where Claude Code installs from.
file(GLOB_RECURSE _marketplace_files RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}/marketplace
    CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/marketplace/.claude-plugin/*
    ${CMAKE_CURRENT_SOURCE_DIR}/marketplace/roost/*)
foreach(file ${_marketplace_files})
    configure_file(marketplace/${file}
        ${ROOST_CLAUDE_PLUGIN_DIR}/claude-marketplace/${file} COPYONLY)
endforeach()
install(DIRECTORY marketplace/
    DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/claude/claude-marketplace
    COMPONENT roost
    # bin/roost-show is run as a program.
    USE_SOURCE_PERMISSIONS)
