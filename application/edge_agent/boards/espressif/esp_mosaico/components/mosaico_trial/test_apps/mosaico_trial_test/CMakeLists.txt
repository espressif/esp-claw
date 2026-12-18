cmake_minimum_required(VERSION 3.22)

set(COMPONENTS main)
include("${CMAKE_CURRENT_LIST_DIR}/../../../../../../../../../tools/test_app/claw_test_app.cmake")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(mosaico_trial_test)
# Mosaico trial worker tests wrap task creation with fault injection on linux.
if(NOT IDF_TARGET STREQUAL "linux")
    message(FATAL_ERROR "mosaico_trial_test supports the linux target only")
endif()
claw_test_app_finalize()
