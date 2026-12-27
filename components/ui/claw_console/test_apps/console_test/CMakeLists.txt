cmake_minimum_required(VERSION 3.22)

set(COMPONENTS main)
include("${CMAKE_CURRENT_LIST_DIR}/../../../../../tools/test_app/claw_test_app.cmake")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(console_test)
# Console ownership tests wrap POSIX stdio and IDF console primitives on linux.
if(NOT IDF_TARGET STREQUAL "linux")
    message(FATAL_ERROR "console_test supports the linux target only")
endif()
claw_test_app_finalize()
