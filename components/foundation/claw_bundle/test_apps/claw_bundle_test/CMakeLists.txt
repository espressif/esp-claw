cmake_minimum_required(VERSION 3.22)

set(COMPONENTS main)
include("${CMAKE_CURRENT_LIST_DIR}/../../../../../tools/test_app/claw_test_app.cmake")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(claw_bundle_test)
claw_test_app_finalize()
