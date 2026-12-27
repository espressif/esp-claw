cmake_minimum_required(VERSION 3.22)

set(COMPONENTS main)
include("${CMAKE_CURRENT_LIST_DIR}/../../../../../tools/test_app/claw_test_app.cmake")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(app_bridges_test)
# App bridge unit tests isolate app_bridges.c against mocked IM/router/Wi-Fi doubles on linux.
if(NOT IDF_TARGET STREQUAL "linux")
    message(FATAL_ERROR "app_bridges_test supports the linux target only")
endif()
claw_test_app_finalize()
