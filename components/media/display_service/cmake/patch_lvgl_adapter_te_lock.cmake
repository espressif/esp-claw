# esp_lvgl_adapter 0.8.0~1 holds the global lvgl_mutex while lv_timer_handler()
# blocks in acquire_stage() waiting for an async TE frame transfer to complete.
# Wait for async TE staging buffers outside lvgl_mutex in a patched copy while
# leaving managed_components untouched.
function(display_service_fix_lvgl_adapter_te_lock)
    set(adapter_comp "")
    if(TARGET idf::espressif__esp_lvgl_adapter)
        set(adapter_comp "espressif__esp_lvgl_adapter")
    elseif(TARGET idf::esp_lvgl_adapter)
        set(adapter_comp "esp_lvgl_adapter")
    else()
        return()
    endif()
    idf_component_get_property(adapter_dir ${adapter_comp} COMPONENT_DIR)
    idf_component_get_property(adapter_lib ${adapter_comp} COMPONENT_LIB)
    set(source "${adapter_dir}/src/adapter/esp_lv_adapter.c")
    set(te_sync_header "${adapter_dir}/src/display/display_te_sync.h")
    if(NOT EXISTS "${source}")
        return()
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
    if(EXISTS "${te_sync_header}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${te_sync_header}")
    endif()
    get_target_property(sources ${adapter_lib} SOURCES)
    set(uses_adapter_src FALSE)
    foreach(src IN LISTS sources)
        if(src STREQUAL "${source}" OR src STREQUAL "src/adapter/esp_lv_adapter.c")
            set(uses_adapter_src TRUE)
            break()
        endif()
    endforeach()
    if(NOT uses_adapter_src)
        return()
    endif()
    file(READ "${source}" original)
    string(FIND "${original}" "adapter_wait_async_te_stage_ready" already_patched)
    if(NOT already_patched EQUAL -1)
        return()
    endif()

    if(NOT EXISTS "${te_sync_header}")
        message(WARNING "display_service: display_te_sync.h not found (${te_sync_header}); skipping TE lock patch.")
        return()
    endif()
    file(READ "${te_sync_header}" te_sync_decl)
    string(FIND "${te_sync_decl}" "esp_lv_adapter_te_sync_is_async" has_is_async)
    string(FIND "${te_sync_decl}" "esp_lv_adapter_te_sync_wait_idle" has_wait_idle)
    if(has_is_async EQUAL -1 OR has_wait_idle EQUAL -1)
        message(WARNING "display_service: display_te_sync.h lacks required async TE helpers (${te_sync_header}); skipping TE lock patch.")
        return()
    endif()

    set(inc_old [=[#include "display_manager.h"
#include "display_bridge.h"]=])
    set(inc_new [=[#include "display_manager.h"
#include "display_te_sync.h"
#include "display_bridge.h"]=])

    set(worker_old [=[/**
 * @brief LVGL worker task]=])
    set(worker_new [=[#define ESP_LV_ADAPTER_TE_STAGE_WAIT_SLICE_MS 10

/* Wait for any in-flight async TE transfer outside lvgl_mutex. This trades
 * single-frame render/transfer overlap for keeping lvgl_mutex free across
 * slow panel transfers until upstream decouples staging waits from the lock. */
static void adapter_wait_async_te_stage_ready(void)
{
    const int32_t wait_slice_ms = (portTICK_PERIOD_MS > ESP_LV_ADAPTER_TE_STAGE_WAIT_SLICE_MS) ?
                                  (int32_t)portTICK_PERIOD_MS : ESP_LV_ADAPTER_TE_STAGE_WAIT_SLICE_MS;

    while (!s_ctx.task_exit_requested && !s_ctx.paused) {
        bool busy = false;
        for (esp_lv_adapter_display_node_t *node = s_ctx.display_list; node; node = node->next) {
            if (node->cfg.dummy_draw_enabled || node->cfg.panel_detached) {
                continue;
            }
            if (!esp_lv_adapter_te_sync_is_async(node->cfg.te_ctx)) {
                continue;
            }
            if (esp_lv_adapter_te_sync_wait_idle(node->cfg.te_ctx, wait_slice_ms) == ESP_ERR_TIMEOUT) {
                busy = true;
                break;
            }
        }
        if (!busy) {
            break;
        }
    }
}

/**
 * @brief LVGL worker task]=])

    set(loop_old [=[        /* Process LVGL timers */
        uint32_t next_delay_ms_raw = s_ctx.config.task_max_delay_ms;
        if (esp_lv_adapter_lock(-1) == ESP_OK) {]=])
    set(loop_new [=[        adapter_wait_async_te_stage_ready();
        if (s_ctx.paused || s_ctx.task_exit_requested) {
            continue;
        }

        /* Process LVGL timers */
        uint32_t next_delay_ms_raw = s_ctx.config.task_max_delay_ms;
        if (esp_lv_adapter_lock(-1) == ESP_OK) {]=])

    string(REPLACE "${inc_old}" "${inc_new}" step1 "${original}")
    if(step1 STREQUAL original)
        message(WARNING "display_service: esp_lv_adapter.c include anchor did not match (${source}); skipping patch.")
        return()
    endif()
    string(REPLACE "${worker_old}" "${worker_new}" step2 "${step1}")
    if(step2 STREQUAL step1)
        message(WARNING "display_service: esp_lv_adapter.c worker anchor did not match (${source}); skipping patch.")
        return()
    endif()
    string(REPLACE "${loop_old}" "${loop_new}" step3 "${step2}")
    if(step3 STREQUAL step2)
        message(WARNING "display_service: esp_lv_adapter.c loop anchor did not match (${source}); skipping patch.")
        return()
    endif()
    set(corrected "${step3}")

    set(patched "${CMAKE_BINARY_DIR}/display_service_patch/esp_lv_adapter.c")
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/display_service_patch")
    set(write_patch TRUE)
    if(EXISTS "${patched}")
        file(READ "${patched}" existing_patch)
        if(existing_patch STREQUAL corrected)
            set(write_patch FALSE)
        endif()
    endif()
    if(write_patch)
        file(WRITE "${patched}" "${corrected}")
    endif()
    list(REMOVE_ITEM sources "${source}" "src/adapter/esp_lv_adapter.c")
    set_property(TARGET ${adapter_lib} PROPERTY SOURCES "${sources};${patched}")
    message(STATUS "display_service: patched esp_lv_adapter.c to wait for async TE stage outside lvgl_mutex")
endfunction()
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL display_service_fix_lvgl_adapter_te_lock)
