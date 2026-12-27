cmake_minimum_required(VERSION 3.22)

set(COMPONENTS main)
include("${CMAKE_CURRENT_LIST_DIR}/../../../../../../tools/test_app/claw_test_app.cmake")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(http_server_test)
# Edge-agent HTTP server JSON and stream queue tests run on linux with stubbed httpd/stream primitives.
if(NOT IDF_TARGET STREQUAL "linux")
    message(FATAL_ERROR "http_server_test supports the linux target only")
endif()
claw_test_app_finalize()
