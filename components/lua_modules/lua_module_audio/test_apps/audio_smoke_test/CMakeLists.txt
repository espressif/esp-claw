# This is the project CMakeLists.txt file for the test subproject
cmake_minimum_required(VERSION 3.16)

set(COMPONENTS main)
set(EXTRA_COMPONENT_DIRS
    "../../../../claw_modules/claw_lua_runtime"
    "../../../../common/claw_hw_registry"
    "../../../../claw_modules/claw_utils"
    "../../../../common/http_reuse"
    "../.."
    "../../../lua_module_storage"
)

if(NOT DEFINED IDF_TARGET)
    set(IDF_TARGET "esp32s3" CACHE STRING "ESP-IDF target")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(audio_smoke_test)
