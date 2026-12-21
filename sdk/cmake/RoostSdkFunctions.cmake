# roost_add_plugin(), for a plugin in or out of the tree. Included by
# RoostSdkConfig.cmake (find_package(RoostSdk)) and by sdk/CMakeLists.txt.
#
#   roost_add_plugin(<target>
#       ID <id> VERSION <version>
#       SOURCES <file>...
#       [MANIFEST <plugin.json.in>]   default: plugin.json.in of the source dir
#       [DESTINATION <dir>]           default: roost-plugins/<id>
#       [COMPONENT <component>]       default: roost-plugin
#       [OUTPUT_DIRECTORY <dir>]      default: ${CMAKE_CURRENT_BINARY_DIR}/<id>
#       [NO_INSTALL]
#       [QT_COMPONENTS <component>...]
#       [QML_MODULE <URI> [QML_SOURCES <file>...] [QML_FILES <file>...]])
#
# Builds a native plugin of the C tier and lays it out as roost expects:
#
#   <output directory>/plugin.json
#   <output directory>/lib/lib<id>.<ext>
#
# <ext> is dylib on macOS and so on Linux, the extension roost adds to
# native.library (docs/design/05-plugins.md).
#
# <target> is a MODULE library with hidden symbol visibility that exports the
# symbols of RoostSdkExports.txt and nothing else, and defines ROOST_PLUGIN_ID
# and ROOST_SDK_UNSTABLE_API; in a project with C++ enabled it asks for C++17
# (cxx_std_17), which roost/plugin.hpp needs. The manifest template is plain JSON; the id, the
# version and native.library and native.sdk are set here, so that the id is
# written in CMakeLists.txt only. install() puts the directory at DESTINATION,
# in COMPONENT: an out-of-tree plugin leaves it alone and gets `roost-plugin`,
# never the unnamed component.
#
# OUTPUT_DIRECTORY is where the plugin directory is laid out. A plugin of the
# tree puts it next to its backend/ and qml/ (${ROOST_PLUGINS_OUTPUT_DIR}/<id>).
# NO_INSTALL installs nothing: neither the library nor plugin.json, which the
# plugin of the tree puts where it wants (its own install() for the manifest,
# roost_install_plugin_binary of cmake/Install.cmake for the library, which
# puts code where the OS wants it: on macOS outside Resources, with a link in
# the plugin directory).
#
# QT_COMPONENTS names the Qt6 components the library uses. They are found
# (find_package(Qt6 REQUIRED COMPONENTS ...)) and linked as Qt6::<component>.
# roost_add_plugin is a macro, so Qt is found in the directory scope of the
# caller, where Qt 6.12.1 finalizes the targets. Qt must be findable by the
# caller (CMAKE_PREFIX_PATH): find_package(RoostSdk) does not provide it.
# native.qt of plugin.json and ROOST_PLUGIN_QT_VERSION are the MAJOR.MINOR of
# the Qt found, the Qt the library is built with. roost
# loads the library when that has the same major as the Qt in roost and a minor
# not higher than it (docs/design/05-plugins.md). Without QT_COMPONENTS the
# library links no Qt, plugin.json has no native.qt, and the source defines
# ROOST_PLUGIN_QT_VERSION as "".
#
# QML_MODULE <URI> makes the library also the plugin of a QML module with C++
# types, the Qt tier of docs/design/05-plugins.md. It implies QT_COMPONENTS Qml.
# The library is made with qt_add_plugin and qt_add_qml_module (PLUGIN_TARGET is
# <target>, NO_CACHEGEN, version 1.0), and lies where the module is:
#
#   <output directory>/qml/<URI, dots as directories>/{qmldir,lib<id>.<ext>,...}
#
# so that one image is both what roost opens as native.library and what the
# engine loads for the `plugin` line of qmldir, and the state of the one is the
# state of the other. plugin.json gets native.library
# "qml/<URI as directories>/lib<id>", native.qt and native.qmlImportPath "qml".
# QML_SOURCES are the C++ files of the module's types (qt_add_qml_module
# SOURCES: the files qmltyperegistrar reads, with QML_ELEMENT and the like),
# QML_FILES its QML files. SOURCES still holds what the library needs, at least
# the file with ROOST_PLUGIN. The library exports the three functions and the
# entry points of a Qt plugin, which RoostSdkQtExports.txt lists, and nothing
# else.
#
# The installed library has no run path (the target's INSTALL_RPATH is empty
# and does not take the link path): it finds Qt in the process that loads it,
# the Qt of roost. The copy in the build directory has the run path of the
# build, for running from there. A plugin of the C tier that needs a run path of
# its own (`$ORIGIN` for a library it bundles) sets INSTALL_RPATH on the target
# after the call.
#
# On macOS the install also makes every Qt dependency of the library @rpath, as
# the official Qt of roost.app names them (RoostSdkQtInstallNames.cmake): a
# library built against a Homebrew Qt records its absolute paths, and loads a
# second QtCore in the app.
include_guard(GLOBAL)

# Where the file of the exports is, whichever way this file was included.
set_property(GLOBAL PROPERTY ROOST_SDK_CMAKE_DIR "${CMAKE_CURRENT_LIST_DIR}")

# roost_sdk_write_exports(<target> <out_var> [QT_PLUGIN]): the file of exports
# in the format of the linker, made from RoostSdkExports.txt, and with QT_PLUGIN
# from RoostSdkQtExports.txt too.
function(roost_sdk_write_exports target out_var)
    get_property(cmake_dir GLOBAL PROPERTY ROOST_SDK_CMAKE_DIR)
    file(STRINGS ${cmake_dir}/RoostSdkExports.txt lines REGEX "^[^#]")
    if(NOT lines)
        message(FATAL_ERROR "${cmake_dir}/RoostSdkExports.txt names no symbol.")
    endif()
    if("QT_PLUGIN" IN_LIST ARGN)
        file(STRINGS ${cmake_dir}/RoostSdkQtExports.txt qt_lines REGEX "^[^#]")
        if(NOT qt_lines)
            message(FATAL_ERROR
                "${cmake_dir}/RoostSdkQtExports.txt names no symbol.")
        endif()
        list(APPEND lines ${qt_lines})
    endif()
    if(APPLE)
        # Mach-O symbols have a leading underscore.
        list(TRANSFORM lines PREPEND "_")
        list(JOIN lines "\n" content)
        set(file ${CMAKE_CURRENT_BINARY_DIR}/${target}.exports)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # The `;` goes into the glue: appended to an element it would only
        # split the CMake list again.
        list(JOIN lines ";\n    " symbols)
        set(content "{\n  global:\n    ${symbols};\n  local:\n    *;\n};")
        set(file ${CMAKE_CURRENT_BINARY_DIR}/${target}.map)
    else()
        message(FATAL_ERROR
            "roost_add_plugin: no list of exports for ${CMAKE_SYSTEM_NAME}.")
    endif()
    file(GENERATE OUTPUT ${file} CONTENT "${content}\n")
    set(${out_var} ${file} PARENT_SCOPE)
endfunction()

# A macro, not a function: Qt must be found in the directory scope of the
# caller. Qt 6.12.1 finalizes targets there, later, and fails with "Qt was not
# found in this directory scope" if find_package(Qt6) ran inside a function.
# The macro only finds Qt; everything else is _roost_add_plugin.
macro(roost_add_plugin)
    # All keywords, so that the list of QT_COMPONENTS ends where roost's does.
    cmake_parse_arguments(_roost_qt
        "NO_INSTALL"
        "ID;VERSION;MANIFEST;DESTINATION;COMPONENT;OUTPUT_DIRECTORY;QML_MODULE"
        "SOURCES;QT_COMPONENTS;QML_SOURCES;QML_FILES" ${ARGN})
    if(_roost_qt_QML_MODULE)
        list(APPEND _roost_qt_QT_COMPONENTS Qml)
    endif()
    if(_roost_qt_QT_COMPONENTS)
        list(REMOVE_DUPLICATES _roost_qt_QT_COMPONENTS)
        # The Qt tier needs the floor of roost itself (CMakeLists.txt of the
        # project: 6.8; QTP0001 needs 6.5): an older Qt fails here, with this
        # message, not in qt_add_qml_module.
        if(_roost_qt_QML_MODULE)
            find_package(Qt6 6.8 REQUIRED COMPONENTS ${_roost_qt_QT_COMPONENTS})
        else()
            find_package(Qt6 REQUIRED COMPONENTS ${_roost_qt_QT_COMPONENTS})
        endif()
    endif()
    unset(_roost_qt_QML_MODULE)
    unset(_roost_qt_QT_COMPONENTS)
    _roost_add_plugin(${ARGV})
endmacro()

# Qt is already found by roost_add_plugin: Qt6_VERSION_* is read here.
function(_roost_add_plugin target)
    cmake_parse_arguments(PARSE_ARGV 1 arg
        "NO_INSTALL"
        "ID;VERSION;MANIFEST;DESTINATION;COMPONENT;OUTPUT_DIRECTORY;QML_MODULE"
        "SOURCES;QT_COMPONENTS;QML_SOURCES;QML_FILES")
    if(arg_UNPARSED_ARGUMENTS OR NOT arg_ID OR NOT arg_VERSION OR NOT arg_SOURCES)
        message(FATAL_ERROR
            "roost_add_plugin(<target> ID <id> VERSION <version> "
            "SOURCES <file>...) needs an id, a version and sources.")
    endif()
    if(arg_NO_INSTALL AND (arg_DESTINATION OR arg_COMPONENT))
        message(FATAL_ERROR "roost_add_plugin: NO_INSTALL and "
            "DESTINATION or COMPONENT do not go together.")
    endif()
    if(NOT arg_ID MATCHES "^[a-z][a-z0-9_-]*$")
        message(FATAL_ERROR "roost_add_plugin: the id \"${arg_ID}\" is not "
            "lower case letters, digits, '-' and '_'.")
    endif()
    if(NOT arg_MANIFEST)
        set(arg_MANIFEST ${CMAKE_CURRENT_SOURCE_DIR}/plugin.json.in)
    elseif(NOT IS_ABSOLUTE "${arg_MANIFEST}")
        set(arg_MANIFEST ${CMAKE_CURRENT_SOURCE_DIR}/${arg_MANIFEST})
    endif()
    if(NOT arg_DESTINATION)
        set(arg_DESTINATION roost-plugins/${arg_ID})
    endif()
    get_target_property(sdk_version RoostSdk::sdk ROOST_SDK_VERSION)
    if(NOT arg_OUTPUT_DIRECTORY)
        set(arg_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/${arg_ID})
    elseif(NOT IS_ABSOLUTE "${arg_OUTPUT_DIRECTORY}")
        set(arg_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/${arg_OUTPUT_DIRECTORY})
    endif()
    set(plugin_dir ${arg_OUTPUT_DIRECTORY})
    # CMake names a MODULE library .so on macOS too; roost looks for .dylib.
    if(APPLE)
        set(plugin_suffix .dylib)
    else()
        set(plugin_suffix .so)
    endif()

    if((arg_QML_SOURCES OR arg_QML_FILES) AND NOT arg_QML_MODULE)
        message(FATAL_ERROR "roost_add_plugin: QML_SOURCES and QML_FILES "
            "need QML_MODULE.")
    endif()
    if(arg_QML_MODULE)
        if(NOT arg_QML_MODULE MATCHES "^[A-Za-z_][A-Za-z0-9_]*(\\.[A-Za-z_][A-Za-z0-9_]*)*$")
            message(FATAL_ERROR "roost_add_plugin: the QML_MODULE \""
                "${arg_QML_MODULE}\" is not a module URI.")
        endif()
        list(APPEND arg_QT_COMPONENTS Qml)
        list(REMOVE_DUPLICATES arg_QT_COMPONENTS)
    endif()
    if(arg_QT_COMPONENTS)
        list(TRANSFORM arg_QT_COMPONENTS PREPEND Qt6:: OUTPUT_VARIABLE qt_targets)
        set(qt_version ${Qt6_VERSION_MAJOR}.${Qt6_VERSION_MINOR})
    endif()

    # Where the library is, relative to the plugin directory, and the name of
    # the file (the same, for roost and for the engine).
    if(arg_QML_MODULE)
        string(REPLACE "." "/" qml_path "${arg_QML_MODULE}")
        # The class name Qt itself gives the plugin of a module.
        string(REPLACE "." "_" qml_class "${arg_QML_MODULE}")
        set(library_subdir qml/${qml_path})
        # PLUGIN_TARGET is the target itself: without it Qt makes a separate
        # library and plugin, and the module's directory is not self-contained
        # (docs/design/05-plugins.md). qt6_*, not qt_*: they exist whatever the
        # caller set for the versionless names.
        qt6_add_plugin(${target} CLASS_NAME ${qml_class}Plugin ${arg_SOURCES})
        # The default resource prefix of a module, :/qt/qml/ (QTP0001), which
        # is the `prefer` line of qmldir.
        qt6_policy(SET QTP0001 NEW)
        # Before qt6_add_qml_module: it writes this name after `plugin` in
        # qmldir.
        set_target_properties(${target} PROPERTIES
            PREFIX lib OUTPUT_NAME ${arg_ID} AUTOMOC ON)
        qt6_add_qml_module(${target}
            PLUGIN_TARGET ${target}
            URI ${arg_QML_MODULE}
            VERSION 1.0
            OUTPUT_DIRECTORY ${plugin_dir}/${library_subdir}
            SOURCES ${arg_QML_SOURCES}
            QML_FILES ${arg_QML_FILES}
            NO_CACHEGEN
            NO_PLUGIN_OPTIONAL)
    else()
        set(library_subdir lib)
        add_library(${target} MODULE ${arg_SOURCES})
    endif()
    target_link_libraries(${target} PRIVATE RoostSdk::sdk)
    # roost/plugin.hpp needs C++17. Asked only where C++ is enabled: a project
    # of LANGUAGES C must keep configuring, so not on RoostSdk::sdk either.
    get_property(enabled_languages GLOBAL PROPERTY ENABLED_LANGUAGES)
    if(CXX IN_LIST enabled_languages)
        target_compile_features(${target} PRIVATE cxx_std_17)
    endif()
    target_compile_definitions(${target} PRIVATE
        ROOST_PLUGIN_ID="${arg_ID}" ROOST_SDK_UNSTABLE_API)
    if(arg_QT_COMPONENTS)
        target_link_libraries(${target} PRIVATE ${qt_targets})
        target_compile_definitions(${target} PRIVATE
            ROOST_PLUGIN_QT_VERSION="${qt_version}")
    endif()
    if(arg_QML_MODULE)
        roost_sdk_write_exports(${target} exports_file QT_PLUGIN)
    else()
        roost_sdk_write_exports(${target} exports_file)
    endif()
    if(APPLE)
        target_link_options(${target} PRIVATE
            "LINKER:-exported_symbols_list,${exports_file}")
    else()
        target_link_options(${target} PRIVATE
            "LINKER:--version-script=${exports_file}")
    endif()
    # $<1:...> keeps a multi-config generator from adding a directory per
    # configuration: the layout is the same in every one.
    set_target_properties(${target} PROPERTIES
        C_VISIBILITY_PRESET hidden
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
        PREFIX lib
        SUFFIX ${plugin_suffix}
        OUTPUT_NAME ${arg_ID}
        LIBRARY_OUTPUT_DIRECTORY $<1:${plugin_dir}/${library_subdir}>
        LINK_DEPENDS ${exports_file}
        # Installed, the library has no run path: CMake sets one for the build
        # tree, and with INSTALL_RPATH_USE_LINK_PATH it would put the
        # directories of the Qt of the build machine into the installed file.
        # The Qt of the process is the one the library must get.
        INSTALL_RPATH ""
        INSTALL_RPATH_USE_LINK_PATH OFF)

    # plugin.json: the template with the id, the version and the native key.
    file(READ ${arg_MANIFEST} manifest)
    string(JSON manifest SET "${manifest}" id "\"${arg_ID}\"")
    string(JSON manifest SET "${manifest}" version "\"${arg_VERSION}\"")
    string(JSON native ERROR_VARIABLE no_native GET "${manifest}" native)
    if(no_native)
        set(native "{}")
    endif()
    string(JSON native SET "${native}" library
        "\"${library_subdir}/lib${arg_ID}\"")
    string(JSON native SET "${native}" sdk "\"${sdk_version}\"")
    if(arg_QT_COMPONENTS)
        string(JSON native SET "${native}" qt "\"${qt_version}\"")
    endif()
    if(arg_QML_MODULE)
        string(JSON native SET "${native}" qmlImportPath "\"qml\"")
    endif()
    string(JSON manifest SET "${manifest}" native "${native}")
    # file(WRITE), not file(GENERATE): a `$<` in a string of the template is
    # text, not a generator expression.
    # Written only when the content changes, so that a configure that changes
    # nothing leaves the mtime alone and nothing that depends on it reruns.
    set(manifest_file ${plugin_dir}/plugin.json)
    set(manifest_text "${manifest}\n")
    set(manifest_old "")
    if(EXISTS ${manifest_file})
        file(READ ${manifest_file} manifest_old)
    endif()
    if(NOT manifest_old STREQUAL manifest_text)
        file(WRITE ${manifest_file} "${manifest_text}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        ${arg_MANIFEST})

    if(arg_NO_INSTALL)
        return()
    endif()
    if(NOT arg_COMPONENT)
        set(arg_COMPONENT roost-plugin)
    endif()
    # The library is installed as a target, not copied: the install drops the
    # run path of the build. The .qrc of a module is an artefact of the build.
    install(DIRECTORY ${plugin_dir}/ DESTINATION ${arg_DESTINATION}
        COMPONENT ${arg_COMPONENT}
        PATTERN lib${arg_ID}${plugin_suffix} EXCLUDE
        PATTERN *_qml_module_dir_map.qrc EXCLUDE)
    install(TARGETS ${target}
        LIBRARY DESTINATION ${arg_DESTINATION}/${library_subdir}
        COMPONENT ${arg_COMPONENT})
    if(APPLE AND arg_QT_COMPONENTS)
        get_property(cmake_dir GLOBAL PROPERTY ROOST_SDK_CMAKE_DIR)
        # The path of the file at install time, as install(TARGETS) put it
        # (DESTDIR included).
        install(CODE "
            set(LIBRARY \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${arg_DESTINATION}/${library_subdir}/lib${arg_ID}${plugin_suffix}\")
            include(\"${cmake_dir}/RoostSdkQtInstallNames.cmake\")
            " COMPONENT ${arg_COMPONENT})
    endif()
endfunction()
