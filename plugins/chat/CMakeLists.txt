# The chat of a session (design.md §7 "Chat", ADR 015): build/<preset>/
# roost-plugins/chat holds plugin.json and the QML module RoostChat in
# qml/RoostChat/ (qmldir, the library, the types), which the manifest key
# native.qmlImportPath makes the window put on the import path. qml/ holds the
# panel chat.view (ChatPanel.qml) that the manifest contributes, over the model,
# and the settings page (ChatSettings.qml).
set(ROOST_CHAT_PLUGIN_DIR ${ROOST_PLUGINS_OUTPUT_DIR}/chat)

configure_file(plugin.json ${ROOST_CHAT_PLUGIN_DIR}/plugin.json COPYONLY)
foreach(file ChatCodeBlock.qml ChatPanel.qml ChatSettings.qml ChatWork.qml)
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

# The colours of the code blocks: Prism (third_party/prism) in a QJSEngine.
# Static, so that tests drive the real thing without the QML module. The Prism
# files and code_tokens.js are Qt resources under :/roost/chat/prism/.
file(GLOB ROOST_PRISM_COMPONENTS RELATIVE ${PROJECT_SOURCE_DIR}/third_party/prism
    CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/third_party/prism/components/*.js)
set(ROOST_PRISM_FILES v4-source.js ${ROOST_PRISM_COMPONENTS})
foreach(file ${ROOST_PRISM_FILES})
    set_source_files_properties(${PROJECT_SOURCE_DIR}/third_party/prism/${file}
        PROPERTIES QT_RESOURCE_ALIAS ${file})
endforeach()
set_source_files_properties(highlight/code_tokens.js
    PROPERTIES QT_RESOURCE_ALIAS code_tokens.js)
add_library(chat_highlight_lib STATIC highlight/code_highlighter.cpp)
target_include_directories(chat_highlight_lib PUBLIC ${PROJECT_SOURCE_DIR}/plugins)
target_link_libraries(chat_highlight_lib PUBLIC Qt6::Qml Qt6::Gui)
set_target_properties(chat_highlight_lib PROPERTIES POSITION_INDEPENDENT_CODE ON)
list(TRANSFORM ROOST_PRISM_FILES PREPEND ${PROJECT_SOURCE_DIR}/third_party/prism/)
qt_add_resources(chat_highlight_lib chat_prism
    PREFIX /roost/chat/prism
    FILES ${ROOST_PRISM_FILES} highlight/code_tokens.js)

# The quote of a range of a message (Markdown with `> `), over QTextDocument:
# a library of its own so that a test drives it without the QML module.
add_library(chat_quote_lib STATIC qml_types/chat_quote.cpp)
target_include_directories(chat_quote_lib PUBLIC ${PROJECT_SOURCE_DIR}/plugins)
target_link_libraries(chat_quote_lib PUBLIC Qt6::Gui)
set_target_properties(chat_quote_lib PROPERTIES POSITION_INDEPENDENT_CODE ON)

# The segments of a message (prose, and each fenced block with its language and
# code), over QTextDocument: a library of its own so that a test drives it
# without the QML module.
add_library(chat_segments_lib STATIC qml_types/chat_segments.cpp)
target_include_directories(chat_segments_lib PUBLIC ${PROJECT_SOURCE_DIR}/plugins)
target_link_libraries(chat_segments_lib PUBLIC chat_highlight_lib chat_quote_lib Qt6::Gui)
set_target_properties(chat_segments_lib PROPERTIES POSITION_INDEPENDENT_CODE ON)

# The QML module RoostChat: a shared plugin the engine loads from the plugin's
# own directory. NO_CACHEGEN, as the modules of roost (src/roost).
qt_add_plugin(chat_qml CLASS_NAME RoostChatPlugin)
qt_add_qml_module(chat_qml
    PLUGIN_TARGET chat_qml
    URI RoostChat
    VERSION 1.0
    OUTPUT_DIRECTORY ${ROOST_CHAT_PLUGIN_DIR}/qml/RoostChat
    SOURCES
        module/chat_model_foreign.cpp
        module/chat_model_foreign.hpp
        qml_types/chat_clipboard.cpp
        qml_types/chat_clipboard.hpp
        qml_types/chat_markdown.cpp
        qml_types/chat_markdown.hpp
    NO_CACHEGEN
)
target_include_directories(chat_qml PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/module
    ${CMAKE_CURRENT_SOURCE_DIR}/qml_types)
target_link_libraries(chat_qml PRIVATE chat_model_lib chat_highlight_lib chat_quote_lib chat_segments_lib
    Qt6::Qml Qt6::Quick Qt6::Gui)

# What the build tree holds, minus the .qrc that is a build artefact: the
# manifest, the panel, qmldir and qmltypes of the module, and its library.
install(FILES plugin.json DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/chat
    COMPONENT roost)
install(FILES qml/ChatCodeBlock.qml qml/ChatPanel.qml qml/ChatSettings.qml
    qml/ChatWork.qml
    DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/chat/qml COMPONENT roost)
install(FILES
    ${ROOST_CHAT_PLUGIN_DIR}/qml/RoostChat/qmldir
    ${ROOST_CHAT_PLUGIN_DIR}/qml/RoostChat/chat_qml.qmltypes
    DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/chat/qml/RoostChat
    COMPONENT roost)
roost_install_plugin_binary(chat chat_qml qml/RoostChat)
