# Whether a binary has the symbols of the code that is meant to be (or not to
# be) in it: every symbol of its table, as nm prints them, against a regular
# expression. Run by ctest as
#   cmake -DBINARY=<file> -DPATTERN=<regex> -DEXPECT=present|absent
#         -P check_symbols.cmake
# "absent" is the check that a feature is not in the binary; the same pattern
# with "present" on the binary that has it is the control that shows the check
# can see (a stripped binary would pass "absent" for nothing).
foreach(_var BINARY PATTERN EXPECT)
    if(NOT ${_var})
        message(FATAL_ERROR "${_var} is not set.")
    endif()
endforeach()
if(NOT EXPECT STREQUAL "present" AND NOT EXPECT STREQUAL "absent")
    message(FATAL_ERROR "EXPECT is present or absent, not \"${EXPECT}\".")
endif()

execute_process(COMMAND nm "${BINARY}"
    OUTPUT_VARIABLE _out ERROR_VARIABLE _err RESULT_VARIABLE _result)
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "nm ${BINARY} failed (${_result}): ${_err}")
endif()
if(_out STREQUAL "")
    message(FATAL_ERROR "nm ${BINARY} printed no symbol (stripped?).")
endif()

string(REPLACE "\n" ";" _lines "${_out}")
set(_matches)
foreach(_line IN LISTS _lines)
    if(_line MATCHES "${PATTERN}")
        list(APPEND _matches "${_line}")
    endif()
endforeach()
list(LENGTH _matches _count)
if(EXPECT STREQUAL "absent" AND _count GREATER 0)
    list(SUBLIST _matches 0 5 _first)
    list(JOIN _first "\n  " _text)
    message(FATAL_ERROR
        "${BINARY} has ${_count} symbols that match ${PATTERN}, e.g.\n  ${_text}")
elseif(EXPECT STREQUAL "present" AND _count EQUAL 0)
    message(FATAL_ERROR "${BINARY} has no symbol that matches ${PATTERN}.")
endif()
message(STATUS "${BINARY}: ${_count} symbols match ${PATTERN} (expected ${EXPECT}).")
