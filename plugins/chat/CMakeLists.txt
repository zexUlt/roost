# The chat of a session (design.md §7 "Chat", ADR 015): build/<preset>/
# roost-plugins/chat holds plugin.json and the QML module RoostChat in
# qml/RoostChat/ (qmldir, the library, the types), which the manifest key
# native.qmlImportPath makes the window put on the import path. qml/ holds the
# panel chat.view (ChatPanel.qml) that the manifest contributes, over the model,
# and the settings page (ChatSettings.qml).
set(ROOST_CHAT_PLUGIN_DIR ${ROOST_PLUGINS_OUTPUT_DIR}/chat)

configure_file(plugin.json ${ROOST_CHAT_PLUGIN_DIR}/plugin.json COPYONLY)
foreach(file AdapterDownload.js ChatBar.qml ChatCodeBlocks.qml ChatDialogCard.qml ChatDrafts.qml ChatMarkdownText.qml ChatPanel.qml ChatSettings.qml ChatStatusLine.qml ChatWork.qml qmldir)
    configure_file(qml/${file} ${ROOST_CHAT_PLUGIN_DIR}/qml/${file} COPYONLY)
endforeach()

# The model of the chat over Qt Core, so that tests drive the real thing
# without a QML engine. Position independent: the QML module links it.
add_library(chat_model_lib STATIC
    model/diff.cpp
    model/item.cpp
    qml_types/chat_model.cpp
)
target_include_directories(chat_model_lib PUBLIC ${PROJECT_SOURCE_DIR}/plugins)
target_link_libraries(chat_model_lib PUBLIC Qt6::Core)
set_target_properties(chat_model_lib PROPERTIES POSITION_INDEPENDENT_CODE ON)
# The module registers ChatModel through QML_FOREIGN, so qmltyperegistrar needs
# the meta types of the library.
qt_extract_metatypes(chat_model_lib)

# The QML module RoostChat: a shared plugin the engine loads from the plugin's
# own directory. NO_CACHEGEN, as the modules of roost (src/roost).
qt_add_plugin(chat_qml CLASS_NAME RoostChatPlugin)
qt_add_qml_module(chat_qml
    PLUGIN_TARGET chat_qml
    URI RoostChat
    VERSION 1.0
    OUTPUT_DIRECTORY ${ROOST_CHAT_PLUGIN_DIR}/qml/RoostChat
    SOURCES
        module/chat_markdown_foreign.cpp
        module/chat_markdown_foreign.hpp
        module/chat_model_foreign.cpp
        module/chat_model_foreign.hpp
        qml_types/chat_clipboard.cpp
        qml_types/chat_clipboard.hpp
    NO_CACHEGEN
)
target_include_directories(chat_qml PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/module
    ${CMAKE_CURRENT_SOURCE_DIR}/qml_types)
target_link_libraries(chat_qml PRIVATE chat_model_lib roost_plugin_markdown
    Qt6::Qml Qt6::Quick Qt6::Gui)

# What the build tree holds, minus the .qrc that is a build artefact: the
# manifest, the panel, qmldir and qmltypes of the module, and its library.
install(FILES plugin.json DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/chat
    COMPONENT roost)
install(FILES qml/AdapterDownload.js qml/ChatCodeBlocks.qml qml/ChatDialogCard.qml
    qml/ChatDrafts.qml qml/qmldir
    qml/ChatMarkdownText.qml qml/ChatPanel.qml
    qml/ChatSettings.qml qml/ChatStatusLine.qml qml/ChatWork.qml qml/ChatBar.qml
    DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/chat/qml COMPONENT roost)
install(FILES
    ${ROOST_CHAT_PLUGIN_DIR}/qml/RoostChat/qmldir
    ${ROOST_CHAT_PLUGIN_DIR}/qml/RoostChat/chat_qml.qmltypes
    DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/chat/qml/RoostChat
    COMPONENT roost)
roost_install_plugin_binary(chat chat_qml qml/RoostChat)
