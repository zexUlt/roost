# The artifacts panel (design.md §6): build/<preset>/roost-plugins/artifacts
# holds plugin.json and the QML module RoostArtifacts in qml/RoostArtifacts/
# (qmldir, the library, the file reader), which the manifest key
# native.qmlImportPath makes the window put on the import path. qml/ holds the
# panel artifacts.view (ArtifactsPanel.qml) that the manifest contributes. No
# backend: the list comes from the backend of the agent (`<agent>.files.*`).
set(ROOST_ARTIFACTS_PLUGIN_DIR ${ROOST_PLUGINS_OUTPUT_DIR}/artifacts)

configure_file(plugin.json ${ROOST_ARTIFACTS_PLUGIN_DIR}/plugin.json COPYONLY)
configure_file(qml/ArtifactsPanel.qml
    ${ROOST_ARTIFACTS_PLUGIN_DIR}/qml/ArtifactsPanel.qml COPYONLY)

# The QML module RoostArtifacts: a shared plugin the engine loads from the
# plugin's own directory. NO_CACHEGEN, as the modules of roost (src/roost).
qt_add_plugin(artifacts_qml CLASS_NAME RoostArtifactsPlugin)
qt_add_qml_module(artifacts_qml
    PLUGIN_TARGET artifacts_qml
    URI RoostArtifacts
    VERSION 1.0
    OUTPUT_DIRECTORY ${ROOST_ARTIFACTS_PLUGIN_DIR}/qml/RoostArtifacts
    SOURCES
        module/chat_markdown_foreign.cpp
        module/chat_markdown_foreign.hpp
        qml_types/artifact_files.cpp
        qml_types/artifact_files.hpp
    NO_CACHEGEN
)
target_include_directories(artifacts_qml PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/module
    ${CMAKE_CURRENT_SOURCE_DIR}/qml_types)
target_link_libraries(artifacts_qml PRIVATE roost_plugin_markdown
    Qt6::Qml Qt6::Quick Qt6::Gui)

# What the build tree holds, minus the .qrc that is a build artefact: the
# manifest, the panel, qmldir and qmltypes of the module, and its library.
install(FILES plugin.json DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/artifacts
    COMPONENT roost)
install(FILES qml/ArtifactsPanel.qml
    DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/artifacts/qml COMPONENT roost)
install(FILES
    ${ROOST_ARTIFACTS_PLUGIN_DIR}/qml/RoostArtifacts/qmldir
    ${ROOST_ARTIFACTS_PLUGIN_DIR}/qml/RoostArtifacts/artifacts_qml.qmltypes
    DESTINATION ${ROOST_INSTALL_PLUGINS_DIR}/artifacts/qml/RoostArtifacts
    COMPONENT roost)
roost_install_plugin_binary(artifacts artifacts_qml qml/RoostArtifacts)
