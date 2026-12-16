# The helper of the PermissionRequest hook of the roost plugin of Claude Code
# (design.md §7, "Диалоги в чате", ADR 016): the hook runs it, it asks roostd
# at the socket and prints the answer of the chat, or nothing. In src/ and not
# in the plugin because hello needs the library versions of the window.
qt_add_executable(roost-claude-hook main.cpp)
target_link_libraries(roost-claude-hook PRIVATE roost_core Qt6::Core Qt6::Network)
set_target_properties(roost-claude-hook PROPERTIES
    INSTALL_RPATH "${ROOST_INSTALL_RPATH}"
    INSTALL_RPATH_USE_LINK_PATH ${ROOST_INSTALL_RPATH_TO_QT})
install(TARGETS roost-claude-hook RUNTIME DESTINATION ${ROOST_INSTALL_BINDIR}
    COMPONENT roost)
