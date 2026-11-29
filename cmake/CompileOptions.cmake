# Warning set applied to every roost target. Qt and libghostty-vt come in as
# imported targets, so their headers are system headers and stay quiet.

add_library(roost_compile_options INTERFACE)
add_library(roost::compile_options ALIAS roost_compile_options)

target_compile_options(roost_compile_options INTERFACE
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wconversion
    -Wsign-conversion
    -Wold-style-cast
    -Wnon-virtual-dtor
    -Woverloaded-virtual
    -Wcast-qual
    -Wdouble-promotion
    -Wformat=2
    -Wimplicit-fallthrough
)

if(ROOST_WERROR)
    target_compile_options(roost_compile_options INTERFACE -Werror)
endif()

# Bounds checks in the standard library outside release builds. Both
# spellings: Linux links libstdc++, macOS links libc++.
target_compile_definitions(roost_compile_options INTERFACE
    $<$<NOT:$<CONFIG:Release>>:_GLIBCXX_ASSERTIONS>
    $<$<NOT:$<CONFIG:Release>>:_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE>
)

# UBSan for a plugin module built from roost/plugin.hpp (the C++ fixtures of
# sdk_host, the bench plugin, notifications_library). The runtime of UBSan is
# linked statically into executables only, so a module compiled with the checks
# has an undefined __ubsan_handle_* and dlopen refuses it. With clang on Linux
# the module links the shared runtime itself and gets an rpath to it (the flags
# of the preset name ASan too, and the executables already carry that runtime).
# Without UBSan in the flags this does nothing. The preset sets the sanitizers
# only through CMAKE_CXX_FLAGS, so the flags are what is tested.
function(roost_enable_ubsan_in_module target)
    if(NOT CMAKE_CXX_FLAGS MATCHES "-fsanitize=[a-z,]*undefined")
        return()
    endif()
    if(NOT (CMAKE_SYSTEM_NAME STREQUAL "Linux"
            AND CMAKE_CXX_COMPILER_ID MATCHES "Clang"))
        # Not the proven case (macOS, GCC): the module stays unchecked.
        target_compile_options(${target} PRIVATE -fno-sanitize=undefined)
        return()
    endif()
    execute_process(COMMAND ${CMAKE_CXX_COMPILER} -print-resource-dir
        RESULT_VARIABLE resource_dir_result
        OUTPUT_VARIABLE resource_dir
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT resource_dir_result EQUAL 0 OR resource_dir STREQUAL "")
        message(FATAL_ERROR
            "UBSan is on for ${target}, but `${CMAKE_CXX_COMPILER} "
            "-print-resource-dir` failed (${resource_dir_result})")
    endif()
    set(runtime_dir ${resource_dir}/lib/linux)
    file(GLOB runtime_files "${runtime_dir}/libclang_rt.ubsan_standalone*.so")
    if(NOT runtime_files)
        message(FATAL_ERROR
            "UBSan is on for ${target}, but there is no "
            "libclang_rt.ubsan_standalone*.so in ${runtime_dir} "
            "(libclang-rt-*-dev)")
    endif()
    target_link_options(${target} PRIVATE -fno-sanitize=address
        -fsanitize=undefined -shared-libsan "LINKER:-rpath,${runtime_dir}")
endfunction()
