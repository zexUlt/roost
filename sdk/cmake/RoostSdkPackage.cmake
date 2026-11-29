# The SDK as an installable package: the component `sdk` holds the header, the
# CMake package (find_package(RoostSdk)) and the licence texts, and nothing
# else; every other install() of the project is in the component `roost`.
#
#   include/roost/*
#   lib/cmake/RoostSdk/*
#   share/doc/roost-sdk/{LICENSE,NOTICE}
#   share/roost-sdk/templates/plugin-native/*
#
# Fixed names, not GNUInstallDirs, as in cmake/Install.cmake.
include(CMakePackageConfigHelpers)

set(_roost_sdk_cmake_dir lib/cmake/RoostSdk)

install(DIRECTORY include/roost DESTINATION include COMPONENT sdk)
install(TARGETS roost_sdk EXPORT RoostSdkTargets COMPONENT sdk)
install(EXPORT RoostSdkTargets NAMESPACE RoostSdk::
    DESTINATION ${_roost_sdk_cmake_dir} COMPONENT sdk)

configure_package_config_file(cmake/RoostSdkConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/RoostSdkConfig.cmake
    INSTALL_DESTINATION ${_roost_sdk_cmake_dir})
# While the SDK is 0.x its minor is the ABI: 0.1 and 0.2 do not match. The
# package is a header and CMake code, so it does not check the pointer size.
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/RoostSdkConfigVersion.cmake
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMinorVersion
    ARCH_INDEPENDENT)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/RoostSdkConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/RoostSdkConfigVersion.cmake
    cmake/RoostSdkFunctions.cmake
    cmake/RoostSdkExports.txt
    cmake/RoostSdkQtExports.txt
    cmake/RoostSdkQtInstallNames.cmake
    DESTINATION ${_roost_sdk_cmake_dir} COMPONENT sdk)

# The template of a native plugin, as it lies in the tree.
# Build trees and the junk of the OS stay out of the archive.
install(DIRECTORY ../templates/plugin-native DESTINATION share/roost-sdk/templates
    COMPONENT sdk
    PATTERN build EXCLUDE
    PATTERN "build-*" EXCLUDE
    PATTERN .DS_Store EXCLUDE)

install(FILES ../LICENSE ../NOTICE
    DESTINATION share/doc/roost-sdk COMPONENT sdk)
