# Workarounds for the pinned Mosaico SDK. Generate patched translation units in
# the build tree; never edit the developer's SDK or affect another board.
if(NOT CONFIG_I2S_ISR_IRAM_SAFE)
    message(FATAL_ERROR "Mosaico requires CONFIG_I2S_ISR_IRAM_SAFE=y; enable it in the existing sdkconfig and rebuild")
endif()
if(CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM LESS 16 OR
   CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM LESS CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM OR
   CONFIG_ESP_WIFI_RX_BA_WIN LESS 16 OR
   CONFIG_ESP_WIFI_RX_BA_WIN GREATER CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM)
    message(FATAL_ERROR "Mosaico requires the PSRAM Wi-Fi RX profile; update the existing sdkconfig to STATIC_RX_BUFFER_NUM=16, DYNAMIC_RX_BUFFER_NUM=32 and RX_BA_WIN=16")
endif()

# Defaults do not replace saved sdkconfig values. Require the board's DRAM
# profile explicitly so an incremental build cannot silently retain large
# protocol buffers or network BSS in internal RAM.
foreach(option
        SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY
        ESP_IRIS_WIRE_BUFFERS_PSRAM
        ESP_IRIS_USB_FIFO_PSRAM
        ESP_IRIS_LOG_RING_STORAGE_PSRAM
        SPI_FLASH_AUTO_SUSPEND)
    if(NOT CONFIG_${option})
        message(FATAL_ERROR "Mosaico requires CONFIG_${option}=y; update the existing sdkconfig for the internal DRAM profile")
    endif()
endforeach()
if(CONFIG_SPI_FLASH_PLACE_FUNCTIONS_IN_IRAM)
    message(FATAL_ERROR "Mosaico requires CONFIG_SPI_FLASH_PLACE_FUNCTIONS_IN_IRAM=n; update the existing sdkconfig for the internal DRAM profile")
endif()

function(mosaico_replace_idf_source component relative_path before after)
    idf_component_get_property(component_dir ${component} COMPONENT_DIR)
    idf_component_get_property(component_lib ${component} COMPONENT_LIB)
    set(original "${component_dir}/${relative_path}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${original}")
    file(READ "${original}" source)
    string(FIND "${source}" "${before}" match)
    if(match EQUAL -1)
        message(FATAL_ERROR "Mosaico SDK workaround no longer matches ${original}; review it before building")
    endif()
    string(REPLACE "${before}" "${after}" source "${source}")
    set(patched "${CMAKE_BINARY_DIR}/mosaico_idf_compat/${component}/${relative_path}")
    get_filename_component(patched_dir "${patched}" DIRECTORY)
    file(MAKE_DIRECTORY "${patched_dir}")
    file(WRITE "${patched}" "${source}")
    mosaico_use_generated_source(${component} "${relative_path}")
endfunction()

function(mosaico_use_generated_source component relative_path)
    idf_component_get_property(component_dir ${component} COMPONENT_DIR)
    idf_component_get_property(component_lib ${component} COMPONENT_LIB)
    set(original "${component_dir}/${relative_path}")
    set(patched "${CMAKE_BINARY_DIR}/mosaico_idf_compat/${component}/${relative_path}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${original}")
    get_target_property(sources ${component_lib} SOURCES)
    set(replaced FALSE)
    set(updated_sources)
    foreach(entry IN LISTS sources)
        get_filename_component(absolute "${entry}" ABSOLUTE BASE_DIR "${component_dir}")
        if(absolute STREQUAL original)
            list(APPEND updated_sources "${patched}")
            set(replaced TRUE)
        else()
            list(APPEND updated_sources "${entry}")
        endif()
    endforeach()
    if(NOT replaced)
        message(FATAL_ERROR "Mosaico SDK source not found in ${component}: ${relative_path}")
    endif()
    set_property(TARGET ${component_lib} PROPERTY SOURCES "${updated_sources}")
endfunction()

# Newlib holds its FILE-pool lock across fclose/VFS close. Rust's raw FATFS
# writes hold the VFS lock while get_fattime/localtime_r takes the environment
# lock. IDF aliases both libc locks to s_common_recursive_mutex, creating an
# ABBA deadlock. Give the FILE pool its own recursive mutex, including callers
# within findfp.o (wrapping only __sfp_lock_acquire would miss those callers).
mosaico_replace_idf_source(esp_libc "src/locks.c"
    "extern StaticSemaphore_t __attribute__((alias(\"s_common_recursive_mutex\"))) __lock___sfp_recursive_mutex;"
    "StaticSemaphore_t __lock___sfp_recursive_mutex;")
set(locks_file "${CMAKE_BINARY_DIR}/mosaico_idf_compat/esp_libc/src/locks.c")
file(READ "${locks_file}" locks_source)
set(init_anchor "    handle = xSemaphoreCreateRecursiveMutexStatic(&s_common_recursive_mutex);")
string(FIND "${locks_source}" "${init_anchor}" init_match)
if(init_match EQUAL -1)
    message(FATAL_ERROR "Mosaico SDK libc lock initialization changed; review the workaround")
endif()
string(REPLACE "${init_anchor}"
    "    handle = xSemaphoreCreateRecursiveMutexStatic(&__lock___sfp_recursive_mutex);\n    assert(handle == (SemaphoreHandle_t) &__lock___sfp_recursive_mutex);\n${init_anchor}"
    locks_source "${locks_source}")
file(WRITE "${locks_file}" "${locks_source}")

# The SPI ISR reads/writes the transaction descriptors embedded in panel IO.
# With ALWAYSINTERNAL=0, ordinary calloc puts them in PSRAM. Allocate this
# control object in internal RAM; the large pixel buffers can still use PSRAM.
mosaico_replace_idf_source(esp_lcd "spi/esp_lcd_panel_io_spi.c"
    "spi_panel_io = calloc(1, sizeof(esp_lcd_panel_io_spi_t) + sizeof(lcd_spi_trans_descriptor_t) * io_config->trans_queue_depth);"
    "spi_panel_io = heap_caps_calloc(1, sizeof(esp_lcd_panel_io_spi_t) + sizeof(lcd_spi_trans_descriptor_t) * io_config->trans_queue_depth, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);")
set(lcd_file "${CMAKE_BINARY_DIR}/mosaico_idf_compat/esp_lcd/spi/esp_lcd_panel_io_spi.c")
file(READ "${lcd_file}" lcd_source)
file(WRITE "${lcd_file}" "#include \"esp_heap_caps.h\"\n${lcd_source}")

# Own protocol state dynamically for the responder lifetime. The SDK singleton
# root and reservation live in external BSS; FreeRTOS allocates TCBs internally.
if(CONFIG_APP_CLAW_LUA_MODULE_MCP OR CONFIG_APP_CLAW_MCP_SERVER)
    if(NOT CONFIG_MDNS_MEMORY_ALLOC_SPIRAM OR NOT CONFIG_MDNS_TASK_CREATE_FROM_SPIRAM)
        message(FATAL_ERROR "Mosaico mDNS requires PSRAM state and task stack allocation")
    endif()
    if(CONFIG_MDNS_NETWORKING_SOCKET)
        message(FATAL_ERROR "Mosaico mDNS dynamic state requires the lwIP networking backend")
    endif()
    idf_component_get_property(mdns_dir espressif__mdns COMPONENT_DIR)
    idf_build_get_property(mosaico_python PYTHON)
    set(mdns_generator "${CMAKE_CURRENT_LIST_DIR}/tools/patch_mdns.py")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${mdns_generator}")
    execute_process(COMMAND "${mosaico_python}" "${mdns_generator}" "${mdns_dir}"
        "${CMAKE_BINARY_DIR}/mosaico_idf_compat/espressif__mdns" RESULT_VARIABLE mdns_patch_result)
    if(NOT mdns_patch_result EQUAL 0)
        message(FATAL_ERROR "Mosaico mDNS dynamic-state patch failed; review the pinned component")
    endif()
    set(mdns_dynamic_sources service pcb netif networking_lwip send utils receive querier responder)
    if(CONFIG_MDNS_ENABLE_BROWSE)
        list(APPEND mdns_dynamic_sources browser)
    endif()
    foreach(mdns_source_name IN LISTS mdns_dynamic_sources)
        mosaico_use_generated_source(espressif__mdns "mdns_${mdns_source_name}.c")
    endforeach()
endif()
