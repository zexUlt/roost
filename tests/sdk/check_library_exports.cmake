# The exports of a native plugin library: exactly the names of
# sdk/cmake/RoostSdkExports.txt, as the linker made them (what a roost_add_plugin
# library is meant to be, 05-plugins.md). Run by ctest as
#   cmake -DLIBRARY=<file> -DEXPORTS=<RoostSdkExports.txt> -P check_library_exports.cmake
# so that the check reads the real library with the nm of the platform and
# takes the list from the file the linker options are made from, not from a
# second copy. For a library with a QML module add
# -DQT_EXPORTS=<RoostSdkQtExports.txt>: the entry points of a Qt plugin are
# expected too, and only then.
foreach(_var LIBRARY EXPORTS)
    if(NOT ${_var})
        message(FATAL_ERROR "${_var} is not set.")
    endif()
endforeach()

if(CMAKE_HOST_APPLE)
    set(_nm_args -gU)
else()
    set(_nm_args -D --defined-only)
endif()
execute_process(COMMAND nm ${_nm_args} "${LIBRARY}"
    OUTPUT_VARIABLE _out ERROR_VARIABLE _err RESULT_VARIABLE _result)
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "nm ${_nm_args} ${LIBRARY} failed (${_result}): ${_err}")
endif()

# A line is "<address> <type> <name>"; the last field is the name. Mach-O names
# have a leading underscore.
set(_found)
string(REPLACE "\n" ";" _lines "${_out}")
foreach(_line IN LISTS _lines)
    if(_line MATCHES "([^ ]+)$")
        set(_name "${CMAKE_MATCH_1}")
        if(CMAKE_HOST_APPLE)
            string(REGEX REPLACE "^_" "" _name "${_name}")
        endif()
        list(APPEND _found "${_name}")
    endif()
endforeach()

file(STRINGS "${EXPORTS}" _expected REGEX "^[^#]")
if(QT_EXPORTS)
    file(STRINGS "${QT_EXPORTS}" _qt_expected REGEX "^[^#]")
    if(NOT _qt_expected)
        message(FATAL_ERROR "${QT_EXPORTS} names no symbol.")
    endif()
    list(APPEND _expected ${_qt_expected})
endif()
list(SORT _found)
list(SORT _expected)
if(NOT _expected)
    message(FATAL_ERROR "${EXPORTS} names no symbol.")
endif()
if(NOT _found STREQUAL _expected)
    list(JOIN _found ", " _found_text)
    list(JOIN _expected ", " _expected_text)
    message(FATAL_ERROR
        "${LIBRARY} exports: ${_found_text}\nexpected: ${_expected_text}")
endif()
message(STATUS "${LIBRARY} exports exactly: ${_expected}")
