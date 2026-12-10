cmake_minimum_required(VERSION 4.2)
project(rsig VERSION 0.2.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
include(CTest)

add_library(rsig INTERFACE)
add_library(rsig::rsig ALIAS rsig)
target_compile_features(rsig INTERFACE cxx_std_20)
target_include_directories(rsig INTERFACE
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
  $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_sources(rsig INTERFACE
  FILE_SET HEADERS
  BASE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}
  FILES rsig/rsig.h
)

install(TARGETS rsig EXPORT rsigTargets
  FILE_SET HEADERS DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(EXPORT rsigTargets
  NAMESPACE rsig::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/rsig
)

configure_package_config_file(cmake/rsigConfig.cmake.in
  ${CMAKE_CURRENT_BINARY_DIR}/rsigConfig.cmake
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/rsig
)
write_basic_package_version_file(
  ${CMAKE_CURRENT_BINARY_DIR}/rsigConfigVersion.cmake
  VERSION ${PROJECT_VERSION}
  COMPATIBILITY SameMinorVersion
  ARCH_INDEPENDENT
)
install(FILES
  ${CMAKE_CURRENT_BINARY_DIR}/rsigConfig.cmake
  ${CMAKE_CURRENT_BINARY_DIR}/rsigConfigVersion.cmake
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/rsig
)
install(FILES LICENSE.txt DESTINATION ${CMAKE_INSTALL_DATADIR}/rsig)

if(BUILD_TESTING)
  find_package(GTest CONFIG REQUIRED)
  include(GoogleTest)
  add_executable(rsig-test
    rsig-test/signal_test.cpp
    rsig-test/slot_test.cpp
    rsig-test/dispatcher_test.cpp
  )
  target_link_libraries(rsig-test PRIVATE rsig::rsig GTest::gtest GTest::gtest_main)
  gtest_discover_tests(rsig-test)
endif()
