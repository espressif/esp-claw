cmake_minimum_required(VERSION 3.22)

set(COMPONENTS main)
include("${CMAKE_CURRENT_LIST_DIR}/../../../../../tools/test_app/claw_test_app.cmake")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(mcp_server_test)
if(IDF_TARGET STREQUAL "linux")
    message(FATAL_ERROR "mcp_server_test runs on chips only: espressif/mcp-c-sdk keeps pointers in uint32_t handles "
                        "(https://github.com/espressif/esp-iot-solution/issues/856)")
endif()
claw_test_app_finalize()
