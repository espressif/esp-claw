cmake_minimum_required(VERSION 3.22)

set(COMPONENTS main)
include("${CMAKE_CURRENT_LIST_DIR}/../../../../../tools/test_app/claw_test_app.cmake")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(system_ui_test)
# System UI home screen tests render against the headless linux LVGL build.
if(NOT IDF_TARGET STREQUAL "linux")
    message(FATAL_ERROR "system_ui_test supports the linux target only")
endif()
claw_test_app_finalize()
