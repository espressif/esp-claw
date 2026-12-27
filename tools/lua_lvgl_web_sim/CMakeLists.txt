cmake_minimum_required(VERSION 3.14)
project(lv_emscripten C CXX)

get_filename_component(ESP_CLAW_ROOT "${PROJECT_SOURCE_DIR}/../.." ABSOLUTE)

include(FetchContent)

set(LV_CONF_PATH "${PROJECT_SOURCE_DIR}/lv_conf.h" CACHE FILEPATH "LVGL config file" FORCE)
set(LV_CONF_INCLUDE_SIMPLE ON CACHE BOOL "Use simple lv_conf include" FORCE)

FetchContent_Declare(
    lvgl
    GIT_REPOSITORY https://github.com/lvgl/lvgl.git
    GIT_TAG v9.5.0
)
FetchContent_MakeAvailable(lvgl)
# LVGL 9.5 ThorVG calls free() without <cstdlib>, which Emscripten 7 libc++ no longer includes transitively.
foreach(lvgl_target lvgl lvgl_thorvg)
    target_compile_options(${lvgl_target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include cstdlib>")
endforeach()

if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.24)
    set(ESP_CLAW_SIM_FETCH_TIMESTAMP_ARGS DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
endif()

FetchContent_Declare(
    lua
    URL https://www.lua.org/ftp/lua-5.5.1.tar.gz
    URL_HASH SHA256=1c4b4068d67061f2a2231ad2b5422e77acea1487ea9890f6320af614f4373dce
    ${ESP_CLAW_SIM_FETCH_TIMESTAMP_ARGS}
)
FetchContent_MakeAvailable(lua)
set(LUA_SRC_DIR ${lua_SOURCE_DIR}/src)
set(LUA_SOURCES
    ${LUA_SRC_DIR}/lapi.c
    ${LUA_SRC_DIR}/lcode.c
    ${LUA_SRC_DIR}/lctype.c
    ${LUA_SRC_DIR}/ldebug.c
    ${LUA_SRC_DIR}/ldo.c
    ${LUA_SRC_DIR}/ldump.c
    ${LUA_SRC_DIR}/lfunc.c
    ${LUA_SRC_DIR}/lgc.c
    ${LUA_SRC_DIR}/llex.c
    ${LUA_SRC_DIR}/lmem.c
    ${LUA_SRC_DIR}/lobject.c
    ${LUA_SRC_DIR}/lopcodes.c
    ${LUA_SRC_DIR}/lparser.c
    ${LUA_SRC_DIR}/lstate.c
    ${LUA_SRC_DIR}/lstring.c
    ${LUA_SRC_DIR}/ltable.c
    ${LUA_SRC_DIR}/ltm.c
    ${LUA_SRC_DIR}/lundump.c
    ${LUA_SRC_DIR}/lvm.c
    ${LUA_SRC_DIR}/lzio.c
    ${LUA_SRC_DIR}/lauxlib.c
    ${LUA_SRC_DIR}/lbaselib.c
    ${LUA_SRC_DIR}/lcorolib.c
    ${LUA_SRC_DIR}/ldblib.c
    ${LUA_SRC_DIR}/liolib.c
    ${LUA_SRC_DIR}/lmathlib.c
    ${LUA_SRC_DIR}/loadlib.c
    ${LUA_SRC_DIR}/loslib.c
    ${LUA_SRC_DIR}/lstrlib.c
    ${LUA_SRC_DIR}/ltablib.c
    ${LUA_SRC_DIR}/lutf8lib.c
    ${LUA_SRC_DIR}/linit.c
)

set(ESP_CLAW_SIM_SOURCES
    sim/esp_claw_sim.c
    sim/sim_esp_compat.c
    sim/sim_development.c
    ${ESP_CLAW_ROOT}/components/media/display_service/headless/display_service_headless.c
    ${ESP_CLAW_ROOT}/components/media/display_service/src/display_service_input.c
    ${ESP_CLAW_ROOT}/components/foundation/claw_utils/src/claw_utils_font.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/headless/lv_eaf_headless.c
    ${ESP_CLAW_ROOT}/components/runtime/claw_lua_runtime/src/claw_lua_value.c
    ${ESP_CLAW_ROOT}/components/runtime/claw_lua_runtime/src/claw_lua_stdlib.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_storage/src/lua_module_storage.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/src/lua_lvgl_diagnostics.c
    ${ESP_CLAW_ROOT}/components/foundation/claw_utils/src/claw_utils_file.c
    ${ESP_CLAW_ROOT}/components/foundation/claw_utils/src/claw_jpeg.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_image/src/lua_image.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_image/src/lua_image_convert.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_image/src/lua_image_format.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_image/src/lua_image_frame.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_image/src/lua_image_jpeg.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_image/src/lua_image_png.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_image/src/lua_image_resize.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_image/src/lua_image_transform.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_image/linux/esp_new_jpeg_linux.c
    sim/lua_image_sim_compat.c
    sim/lua_display_sim.c
    sim/lua_audio_sim.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_display/src/display_accel.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_display/src/display_dirty.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_display/src/display_diff.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_display/src/display_core.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_display/src/lua_display_context.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_display/src/lua_display_image.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_display/src/lua_display_input.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_display/src/lua_display_mesh.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_display/src/lua_display_paint.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_display/src/lua_display_path.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_display/src/lua_display_profile.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_display/src/lua_display_screen.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_display/src/lua_display_surface.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_display/src/lua_display_text.c
    ${ESP_CLAW_ROOT}/components/media/canvas2d/src/canvas2d.c
    ${ESP_CLAW_ROOT}/components/media/canvas2d/src/canvas2d_blend.c
    ${ESP_CLAW_ROOT}/components/media/canvas2d/src/canvas2d_gradient.c
    ${ESP_CLAW_ROOT}/components/media/canvas2d/src/canvas2d_image.c
    ${ESP_CLAW_ROOT}/components/media/canvas2d/src/canvas2d_mesh.c
    ${ESP_CLAW_ROOT}/components/media/canvas2d/src/canvas2d_outline.c
    ${ESP_CLAW_ROOT}/components/media/canvas2d/src/canvas2d_path.c
    ${ESP_CLAW_ROOT}/components/media/canvas2d/src/canvas2d_raster.c
    ${ESP_CLAW_ROOT}/components/media/canvas2d/src/canvas2d_shadow.c
    ${ESP_CLAW_ROOT}/components/media/canvas2d/src/canvas2d_shapes.c
    ${ESP_CLAW_ROOT}/components/media/canvas2d/src/canvas2d_text.c
    ${ESP_CLAW_ROOT}/components/media/canvas2d/src/canvas2d_ttf.c
    ${ESP_CLAW_ROOT}/components/media/esp_painter/font/basic_font_24.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/src/lua_module_lvgl.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/src/lua_lvgl_anim.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/src/lua_lvgl_image.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/src/lua_lvgl_line.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/src/lua_lvgl_demos.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/src/lua_lvgl_eaf.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/src/lua_lvgl_events.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/src/lua_lvgl_font.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/src/lua_lvgl_layout.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/src/lua_lvgl_methods.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/src/lua_lvgl_object.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/src/lua_lvgl_parse.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/src/lua_lvgl_runtime.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/src/lua_lvgl_style.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/src/lua_lvgl_symbols.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/src/lua_lvgl_value.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/src/lua_lvgl_widgets_core.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/src/lua_lvgl_widgets_data.c
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/src/lua_lvgl_widgets_nav.c
    ${LUA_SOURCES}
)

# Embed the audio service in both normal and single-file shells.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/sim/audio.js")
file(READ "${PROJECT_SOURCE_DIR}/sim/audio.js" SIM_AUDIO_JS)
configure_file(esp_claw_shell.html esp_claw_shell.html @ONLY)

# Limit port setup to the PNG translation unit and the final link to avoid parallel emcc cache initialization.
set_source_files_properties(${ESP_CLAW_ROOT}/components/lua_modules/lua_module_image/src/lua_image_png.c
    PROPERTIES COMPILE_OPTIONS "--use-port=libpng")
set(ESP_CLAW_SIM_COMMON_LINK_FLAGS "-O3 --shell-file ${CMAKE_CURRENT_BINARY_DIR}/esp_claw_shell.html -s USE_SDL=2 --use-port=libpng -s ASYNCIFY=1 -s ASYNCIFY_STACK_SIZE=262144 -s EXPORTED_RUNTIME_METHODS=['ccall','FS']")
set(ESP_CLAW_SIM_RUNTIME_ASSETS "--preload-file ${PROJECT_SOURCE_DIR}/sim_assets/fonts@/fonts --preload-file ${PROJECT_SOURCE_DIR}/sim_assets/audio.lua@/sim/audio.lua")
set(ESP_CLAW_SIM_EMBED_ASSETS "--embed-file ${PROJECT_SOURCE_DIR}/sim_assets/fonts@/fonts --embed-file ${PROJECT_SOURCE_DIR}/sim_assets/audio.lua@/sim/audio.lua")
string(APPEND ESP_CLAW_SIM_RUNTIME_ASSETS " --preload-file ${PROJECT_SOURCE_DIR}/sim_assets/ipc.lua@/sim/ipc.lua")
set(APP_DATA_LIB "${ESP_CLAW_ROOT}/components/lua_modules/lua_module_app/lib/app_data.lua")
string(APPEND ESP_CLAW_SIM_RUNTIME_ASSETS " --preload-file ${APP_DATA_LIB}@/system/scripts/builtin/lib/app_data.lua")
string(APPEND ESP_CLAW_SIM_EMBED_ASSETS " --embed-file ${PROJECT_SOURCE_DIR}/sim_assets/ipc.lua@/sim/ipc.lua")
string(APPEND ESP_CLAW_SIM_EMBED_ASSETS " --embed-file ${APP_DATA_LIB}@/system/scripts/builtin/lib/app_data.lua")

function(configure_esp_claw_sim_target target_name)
set_property(TARGET ${target_name} APPEND PROPERTY LINK_DEPENDS "${APP_DATA_LIB}" "${PROJECT_SOURCE_DIR}/sim_assets/ipc.lua")
set_property(TARGET ${target_name} APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/esp_claw_shell.html" "${PROJECT_SOURCE_DIR}/sim_assets/audio.lua")
target_include_directories(${target_name} PRIVATE
    ${LUA_SRC_DIR}
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_display/include
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_display/src
    ${ESP_CLAW_ROOT}/components/media/canvas2d/include
    ${ESP_CLAW_ROOT}/components/media/canvas2d/src
    ${ESP_CLAW_ROOT}/components/media/canvas2d/third_party/stb
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_image/include
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_image/src
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_image/linux
    ${ESP_CLAW_ROOT}/components/media/esp_painter/include
    ${PROJECT_SOURCE_DIR}/sim/compat
    ${ESP_CLAW_ROOT}/components/media/display_service/include
    ${ESP_CLAW_ROOT}/components/media/display_service/headless
    ${ESP_CLAW_ROOT}/components/media/display_service/src
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/headless
    ${ESP_CLAW_ROOT}/components/runtime/claw_lua_runtime/include
    ${ESP_CLAW_ROOT}/components/runtime/claw_lua_runtime/src
    ${ESP_CLAW_ROOT}/components/foundation/claw_utils/include
    ${ESP_CLAW_ROOT}/components/foundation/claw_hw_registry/include
    ${lvgl_SOURCE_DIR}
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/include
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_lvgl/src
    ${ESP_CLAW_ROOT}/components/lua_modules/lua_module_storage/src
)
# Firmware Lua numbers: int32 integers and float32 floats. ESP-IDF defines _GNU_SOURCE globally; musl needs it for fopencookie().
target_compile_definitions(${target_name} PRIVATE LUA_32BITS=1 CONFIG_ESP_PAINTER_BASIC_FONT_24=1 _GNU_SOURCE)
target_compile_options(${target_name} PRIVATE -O3)
target_link_libraries(${target_name}
    lvgl
    lvgl_examples
    lvgl_demos
    lvgl_thorvg
)
endfunction()

add_executable(esp_claw_sim ${ESP_CLAW_SIM_SOURCES})
configure_esp_claw_sim_target(esp_claw_sim)
set_target_properties(esp_claw_sim PROPERTIES
    SUFFIX ".html"
    LINK_FLAGS "${ESP_CLAW_SIM_COMMON_LINK_FLAGS} ${ESP_CLAW_SIM_RUNTIME_ASSETS}"
)

add_executable(esp_claw_sim_release ${ESP_CLAW_SIM_SOURCES})
configure_esp_claw_sim_target(esp_claw_sim_release)
set_target_properties(esp_claw_sim_release PROPERTIES
    SUFFIX ".html"
    LINK_FLAGS "${ESP_CLAW_SIM_COMMON_LINK_FLAGS} ${ESP_CLAW_SIM_EMBED_ASSETS} -s SINGLE_FILE=1"
)
