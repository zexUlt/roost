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
#       [QT_COMPONENTS <component>...])
#
# Builds a native plugin of the C tier and lays it out as roost expects:
#
#   <output directory>/plugin.json
#   <output directory>/lib/lib<id>.<ext>
#
# <ext> is dylib on macOS and so on Linux, the extension roost adds to
# native.library (05-plugins.md).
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
# Qt must be findable by the caller (CMAKE_PREFIX_PATH): find_package(RoostSdk)
# does not provide it. native.qt of plugin.json and ROOST_PLUGIN_QT_VERSION are
# the MAJOR.MINOR of the Qt found, the Qt the library is built with. roost
# loads the library when that has the same major as the Qt in roost and a minor
# not higher than it (05-plugins.md). Without QT_COMPONENTS the library links
# no Qt, plugin.json has no native.qt, and the source defines
# ROOST_PLUGIN_QT_VERSION as "".
include_guard(GLOBAL)

# Where the file of the exports is, whichever way this file was included.
set_property(GLOBAL PROPERTY ROOST_SDK_CMAKE_DIR "${CMAKE_CURRENT_LIST_DIR}")

# roost_sdk_write_exports(<target> <out_var>): the file of exports in the
# format of the linker, made from RoostSdkExports.txt.
function(roost_sdk_write_exports target out_var)
    get_property(cmake_dir GLOBAL PROPERTY ROOST_SDK_CMAKE_DIR)
    file(STRINGS ${cmake_dir}/RoostSdkExports.txt lines REGEX "^[^#]")
    if(NOT lines)
        message(FATAL_ERROR "${cmake_dir}/RoostSdkExports.txt names no symbol.")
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

function(roost_add_plugin target)
    cmake_parse_arguments(PARSE_ARGV 1 arg
        "NO_INSTALL"
        "ID;VERSION;MANIFEST;DESTINATION;COMPONENT;OUTPUT_DIRECTORY"
        "SOURCES;QT_COMPONENTS")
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

    add_library(${target} MODULE ${arg_SOURCES})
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
        find_package(Qt6 REQUIRED COMPONENTS ${arg_QT_COMPONENTS})
        list(TRANSFORM arg_QT_COMPONENTS PREPEND Qt6:: OUTPUT_VARIABLE qt_targets)
        target_link_libraries(${target} PRIVATE ${qt_targets})
        set(qt_version ${Qt6_VERSION_MAJOR}.${Qt6_VERSION_MINOR})
        target_compile_definitions(${target} PRIVATE
            ROOST_PLUGIN_QT_VERSION="${qt_version}")
    endif()
    roost_sdk_write_exports(${target} exports_file)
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
        PREFIX ""
        SUFFIX ${plugin_suffix}
        OUTPUT_NAME lib${arg_ID}
        LIBRARY_OUTPUT_DIRECTORY $<1:${plugin_dir}/lib>
        LINK_DEPENDS ${exports_file})

    # plugin.json: the template with the id, the version and the native key.
    file(READ ${arg_MANIFEST} manifest)
    string(JSON manifest SET "${manifest}" id "\"${arg_ID}\"")
    string(JSON manifest SET "${manifest}" version "\"${arg_VERSION}\"")
    string(JSON native ERROR_VARIABLE no_native GET "${manifest}" native)
    if(no_native)
        set(native "{}")
    endif()
    string(JSON native SET "${native}" library "\"lib/lib${arg_ID}\"")
    string(JSON native SET "${native}" sdk "\"${sdk_version}\"")
    if(arg_QT_COMPONENTS)
        string(JSON native SET "${native}" qt "\"${qt_version}\"")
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
    install(DIRECTORY ${plugin_dir}/ DESTINATION ${arg_DESTINATION}
        COMPONENT ${arg_COMPONENT})
endfunction()
