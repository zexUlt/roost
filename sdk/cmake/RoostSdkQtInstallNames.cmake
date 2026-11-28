# Run at install time by roost_add_plugin on macOS, for a library that links Qt
# (cmake -P, or include() from install(CODE) with LIBRARY set):
#
#   -DLIBRARY=<the installed library>
#
# A library built against a Qt that is not a framework of an @rpath install
# name (Homebrew, a Qt in a prefix) records the absolute path of every Qt
# library it links. Loaded in a roost.app that carries the official Qt, whose
# install names are @rpath/..., dyld takes those paths for other files and loads
# a second QtCore (#415). The dependencies are read from the installed file
# (otool -L), not from CMake: Qt6CoreTargets says @rpath even for a Qt whose
# files say otherwise. Each Qt dependency that is not @rpath already is
# changed to
#
#   @rpath/<Name>.framework/Versions/<V>/<Name>   (a framework)
#   @rpath/<file>                                 (a plain libQt6*.dylib)
#
# and the file is signed again ad hoc: install_name_tool leaves an invalid
# signature, and arm64 refuses to load it.
if(NOT LIBRARY OR NOT EXISTS "${LIBRARY}")
    message(FATAL_ERROR "RoostSdkQtInstallNames: LIBRARY \"${LIBRARY}\" "
        "is not a file.")
endif()
execute_process(COMMAND otool -L "${LIBRARY}"
    RESULT_VARIABLE otool_result OUTPUT_VARIABLE otool_output
    ERROR_VARIABLE otool_error)
if(NOT otool_result EQUAL 0)
    message(FATAL_ERROR "otool -L ${LIBRARY} failed: ${otool_error}")
endif()
string(REPLACE "\n" ";" otool_lines "${otool_output}")
set(change_arguments "")
foreach(line IN LISTS otool_lines)
    # "\t<install name> (compatibility version ..., current version ...)"
    if(NOT line MATCHES "^[ \t]+(.+) \\(compatibility version")
        continue()
    endif()
    set(name "${CMAKE_MATCH_1}")
    if(name MATCHES "^@rpath/")
        continue()
    endif()
    # CMake regular expressions have no back references: the two names of a
    # framework are compared below.
    if(name MATCHES "/(Qt[A-Za-z0-9_]*)\\.framework/Versions/([^/]+)/(Qt[A-Za-z0-9_]*)$"
       AND CMAKE_MATCH_1 STREQUAL CMAKE_MATCH_3)
        set(new "@rpath/${CMAKE_MATCH_1}.framework/Versions/${CMAKE_MATCH_2}/${CMAKE_MATCH_1}")
    elseif(name MATCHES "/(libQt6[^/]*\\.dylib)$")
        set(new "@rpath/${CMAKE_MATCH_1}")
    else()
        continue()
    endif()
    list(APPEND change_arguments -change "${name}" "${new}")
endforeach()
if(NOT change_arguments)
    return()
endif()
execute_process(COMMAND install_name_tool ${change_arguments} "${LIBRARY}"
    RESULT_VARIABLE tool_result ERROR_VARIABLE tool_error)
if(NOT tool_result EQUAL 0)
    message(FATAL_ERROR "install_name_tool on ${LIBRARY} failed: ${tool_error}")
endif()
execute_process(COMMAND codesign -f -s - "${LIBRARY}"
    RESULT_VARIABLE sign_result ERROR_VARIABLE sign_error)
if(NOT sign_result EQUAL 0)
    message(FATAL_ERROR "codesign of ${LIBRARY} failed: ${sign_error}")
endif()
message(STATUS "Qt install names of ${LIBRARY} made @rpath")
