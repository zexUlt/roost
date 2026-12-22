# The Markdown of plugin panels: the HTML of a message with coloured code
# (ChatMarkdown) and the quote of a range of it. Static, so that each QML module
# links it and tests drive the real thing without a module. A module registers
# ChatMarkdown with QML_FOREIGN.

# The colours of the code blocks: Prism (third_party/prism) in a QJSEngine. The
# Prism files and code_tokens.js are Qt resources under :/roost/chat/prism/.
file(GLOB ROOST_PRISM_COMPONENTS RELATIVE ${PROJECT_SOURCE_DIR}/third_party/prism
    CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/third_party/prism/components/*.js)
set(ROOST_PRISM_FILES v4-source.js ${ROOST_PRISM_COMPONENTS})
foreach(file ${ROOST_PRISM_FILES})
    set_source_files_properties(${PROJECT_SOURCE_DIR}/third_party/prism/${file}
        PROPERTIES QT_RESOURCE_ALIAS ${file})
endforeach()
set_source_files_properties(highlight/code_tokens.js
    PROPERTIES QT_RESOURCE_ALIAS code_tokens.js)

add_library(roost_plugin_markdown STATIC
    highlight/code_highlighter.cpp
    qml_types/chat_markdown.cpp
    qml_types/chat_markdown.hpp
    qml_types/chat_quote.cpp
)
target_include_directories(roost_plugin_markdown PUBLIC ${PROJECT_SOURCE_DIR}/plugins)
target_link_libraries(roost_plugin_markdown PUBLIC Qt6::Qml Qt6::Gui Qt6::Quick)
# Position independent: the QML modules link it.
set_target_properties(roost_plugin_markdown PROPERTIES POSITION_INDEPENDENT_CODE ON)
# A module registers ChatMarkdown through QML_FOREIGN, so qmltyperegistrar
# needs the meta types of the library.
qt_extract_metatypes(roost_plugin_markdown)
list(TRANSFORM ROOST_PRISM_FILES PREPEND ${PROJECT_SOURCE_DIR}/third_party/prism/)
qt_add_resources(roost_plugin_markdown chat_prism
    PREFIX /roost/chat/prism
    FILES ${ROOST_PRISM_FILES} highlight/code_tokens.js)
