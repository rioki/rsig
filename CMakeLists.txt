cmake_minimum_required(VERSION 4.2)
project(rsig VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(GTest CONFIG REQUIRED)

include(CTest)

set(HEADERS_RSIG
  rsig/rsig.h
)

enable_testing()

include_directories(.)
include(GoogleTest)
add_executable(rsig-test
  rsig-test/signal_test.cpp
  rsig-test/slot_test.cpp
)
target_link_libraries(rsig-test PRIVATE GTest::gtest GTest::gtest_main)
gtest_discover_tests(rsig-test)
