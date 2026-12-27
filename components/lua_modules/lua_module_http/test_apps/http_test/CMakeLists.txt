cmake_minimum_required(VERSION 3.22)

set(COMPONENTS main)
include("${CMAKE_CURRENT_LIST_DIR}/../../../../../tools/test_app/claw_test_app.cmake")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(http_test)
# Unit cases wrap esp_http_client and advance synthetic esp_timer time on linux.
if(NOT IDF_TARGET STREQUAL "linux")
    message(FATAL_ERROR "http_test supports the linux target only")
endif()
claw_test_app_finalize()
