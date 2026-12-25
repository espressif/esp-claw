if(IDF_TARGET STREQUAL "linux")
    # No panel on linux: the headless service shared with the web simulator drives a virtual display.
    idf_component_register(
        SRCS
            "headless/display_service_headless.c"
            "headless/display_service_port_linux.c"
            "src/display_service_input.c"
        INCLUDE_DIRS
            "include"
        PRIV_INCLUDE_DIRS
            "headless"
            "src"
        REQUIRES
            lvgl
        PRIV_REQUIRES
            esp_timer
    )
    return()
endif()

set(display_service_sources
    "src/display_service.c"
    "src/display_service_input.c"
)
set(display_service_private_deps)
if(CONFIG_DISPLAY_SERVICE_RAW_TE_SYNC)
    list(APPEND display_service_sources "src/display_service_raw_te.c")
endif()
if(IDF_TARGET MATCHES "^(esp32|esp32s2|esp32s3|esp32c5|esp32c6|esp32h2|esp32p4|esp32s31)$")
    list(APPEND display_service_private_deps esp_driver_gpio esp_driver_pcnt esp_timer)
endif()

idf_component_register(
    SRCS
        ${display_service_sources}
    INCLUDE_DIRS
        "include"
    REQUIRES
        esp_board_manager
        esp_lcd
        esp_lcd_touch
        esp_lvgl_adapter
        lvgl
    PRIV_REQUIRES
        ${display_service_private_deps}
)

# ILI9341 2.1.0 discards TX errors, leaving synchronous draws waiting for a missing ISR.
# Compile a corrected copy; registry sources remain untouched.
function(display_service_fix_ili9341_tx_error)
    if(NOT TARGET idf::espressif__esp_lcd_ili9341)
        return()
    endif()
    idf_component_get_property(panel_dir espressif__esp_lcd_ili9341 COMPONENT_DIR)
    idf_component_get_property(panel_lib espressif__esp_lcd_ili9341 COMPONENT_LIB)
    set(source "${panel_dir}/esp_lcd_ili9341.c")
    file(READ "${source}" original)
    string(REPLACE "    esp_lcd_panel_io_tx_color(io, LCD_CMD_RAMWR, color_data, len);"
           "    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_color(io, LCD_CMD_RAMWR, color_data, len), TAG, \"io tx color failed\");"
           corrected "${original}")
    if(corrected STREQUAL original)
        return()
    endif()
    set(patched "${CMAKE_BINARY_DIR}/display_service_patch/esp_lcd_ili9341.c")
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/display_service_patch")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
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
    get_target_property(sources ${panel_lib} SOURCES)
    list(REMOVE_ITEM sources "${source}" "esp_lcd_ili9341.c")
    set_property(TARGET ${panel_lib} PROPERTY SOURCES "${sources};${patched}")
endfunction()
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL display_service_fix_ili9341_tx_error)

# IDF 6.2 (1814bc1fd8d) removed software chunking from esp_lcd_panel_io_spi.c, causing
# SPI transfers larger than max_transfer_sz (and GP-SPI3 transfers > 32 KB) to fail.
# Restore the IDF 6.1 chunking loop in a patched copy while leaving IDF sources untouched.
function(display_service_fix_spi_lcd_tx_chunk)
    if(NOT TARGET idf::esp_lcd)
        return()
    endif()
    idf_component_get_property(lcd_dir esp_lcd COMPONENT_DIR)
    idf_component_get_property(lcd_lib esp_lcd COMPONENT_LIB)
    set(source "${lcd_dir}/spi/esp_lcd_panel_io_spi.c")
    if(NOT EXISTS "${source}")
        return()
    endif()
    get_target_property(sources ${lcd_lib} SOURCES)
    set(uses_spi_panel_io FALSE)
    foreach(src IN LISTS sources)
        if(src STREQUAL "${source}" OR src STREQUAL "spi/esp_lcd_panel_io_spi.c")
            set(uses_spi_panel_io TRUE)
            break()
        endif()
    endforeach()
    if(NOT uses_spi_panel_io)
        return()
    endif()
    file(READ "${source}" original)
    string(FIND "${original}" "spi_trans_max_bytes" has_chunk_field)
    string(FIND "${original}" "spi_bus_get_max_transaction_len" has_max_len)
    if(NOT has_chunk_field EQUAL -1 OR NOT has_max_len EQUAL -1)
        return()
    endif()

    set(field_old [=[    spi_device_handle_t spi_dev; // SPI device handle
    gpio_num_t dc_gpio_num;      // D/C line GPIO number]=])
    set(field_new [=[    spi_device_handle_t spi_dev; // SPI device handle
    size_t spi_trans_max_bytes;  // Maximum bytes that can be transmitted in one spi transaction
    gpio_num_t dc_gpio_num;      // D/C line GPIO number]=])

    set(init_old [=[    *ret_io = &(spi_panel_io->base);
    ESP_LOGD(TAG, "new spi lcd panel io @%p", spi_panel_io);]=])
    set(init_new [=[    size_t max_trans_bytes = 0;
    ESP_GOTO_ON_ERROR(spi_bus_get_max_transaction_len((spi_host_device_t)bus, &max_trans_bytes), err, TAG, "get spi max transaction len failed");
    spi_panel_io->spi_trans_max_bytes = max_trans_bytes;

    *ret_io = &(spi_panel_io->base);
    ESP_LOGD(TAG, "new spi lcd panel io @%p, max_trans_bytes: %d", spi_panel_io, (int)max_trans_bytes);]=])

    set(tx_old [=[    if (spi_panel_io->num_trans_inflight < spi_panel_io->queue_size) {
        // get the next available transaction
        lcd_trans = &spi_panel_io->trans_pool[spi_panel_io->num_trans_inflight];
    } else {
        // transaction pool has used up, recycle one transaction
        ret = spi_device_get_trans_result(spi_panel_io->spi_dev, &spi_trans, portMAX_DELAY);
        ESP_GOTO_ON_ERROR(ret, err, TAG, "recycle spi transactions failed");
        lcd_trans = __containerof(spi_trans, lcd_spi_trans_descriptor_t, base);
        spi_panel_io->num_trans_inflight--;
    }
    memset(lcd_trans, 0, sizeof(lcd_spi_trans_descriptor_t));

    lcd_trans->base.user = spi_panel_io;
    lcd_trans->flags.dc_gpio_level = spi_panel_io->flags.dc_data_level; // set D/C level in data phase
    lcd_trans->flags.en_trans_done_cb = 1;
    lcd_trans->base.length = color_size * 8; // transaction length is in bits
    lcd_trans->base.tx_buffer = color;
    if (color && color_size && esp_ptr_external_ram(color) && spi_panel_io->flags.psram_dma_direct) {
        // When the color buffer resides in PSRAM, set the DMA PSRAM flag
        lcd_trans->base.flags |= SPI_TRANS_DMA_USE_PSRAM;
    }
    if (spi_panel_io->flags.octal_mode) {
        // use 8 lines for transmitting command, address and data
        lcd_trans->base.flags |= (SPI_TRANS_MULTILINE_CMD | SPI_TRANS_MULTILINE_ADDR | SPI_TRANS_MODE_OCT);
    } else if (spi_panel_io->flags.quad_mode) {
        // use 4 lines only for transmitting data
        lcd_trans->base.flags |= SPI_TRANS_MODE_QIO;
    }

    // color data is usually large, using queue+blocking mode
    ret = spi_device_queue_trans(spi_panel_io->spi_dev, &lcd_trans->base, portMAX_DELAY);
    ESP_GOTO_ON_ERROR(ret, err, TAG, "spi transmit (queue) color failed");
    spi_panel_io->num_trans_inflight++;]=])

    set(tx_new [=[    bool color_in_psram = color && color_size && esp_ptr_external_ram(color);

    // if the color buffer is big, we want to split it into chunks, and queue the chunks one by one
    do {
        size_t chunk_size = color_size;

        if (spi_panel_io->num_trans_inflight < spi_panel_io->queue_size) {
            // get the next available transaction
            lcd_trans = &spi_panel_io->trans_pool[spi_panel_io->num_trans_inflight];
        } else {
            // transaction pool has used up, recycle one transaction
            ret = spi_device_get_trans_result(spi_panel_io->spi_dev, &spi_trans, portMAX_DELAY);
            ESP_GOTO_ON_ERROR(ret, err, TAG, "recycle spi transactions failed");
            lcd_trans = __containerof(spi_trans, lcd_spi_trans_descriptor_t, base);
            spi_panel_io->num_trans_inflight--;
        }
        memset(lcd_trans, 0, sizeof(lcd_spi_trans_descriptor_t));

        // SPI per-transfer size has its limitation, if the color buffer is too big, we need to split it into multiple chunks
        if (spi_panel_io->spi_trans_max_bytes > 0 && chunk_size > spi_panel_io->spi_trans_max_bytes) {
            // cap the transfer size to the maximum supported by the bus
            chunk_size = spi_panel_io->spi_trans_max_bytes;
            lcd_trans->base.flags |= SPI_TRANS_CS_KEEP_ACTIVE;
        } else {
            // mark en_trans_done_cb only at the last round to avoid premature completion callback
            lcd_trans->flags.en_trans_done_cb = 1;
            lcd_trans->base.flags &= ~SPI_TRANS_CS_KEEP_ACTIVE;
        }

        lcd_trans->base.user = spi_panel_io;
        lcd_trans->flags.dc_gpio_level = spi_panel_io->flags.dc_data_level; // set D/C level in data phase
        lcd_trans->base.length = chunk_size * 8; // transaction length is in bits
        lcd_trans->base.tx_buffer = color;
        if (color_in_psram && spi_panel_io->flags.psram_dma_direct) {
            // When the color buffer resides in PSRAM, set the DMA PSRAM flag
            lcd_trans->base.flags |= SPI_TRANS_DMA_USE_PSRAM;
        }
        if (spi_panel_io->flags.octal_mode) {
            // use 8 lines for transmitting command, address and data
            lcd_trans->base.flags |= (SPI_TRANS_MULTILINE_CMD | SPI_TRANS_MULTILINE_ADDR | SPI_TRANS_MODE_OCT);
        } else if (spi_panel_io->flags.quad_mode) {
            // use 4 lines only for transmitting data
            lcd_trans->base.flags |= SPI_TRANS_MODE_QIO;
        }

        // color data is usually large, using queue+blocking mode
        ret = spi_device_queue_trans(spi_panel_io->spi_dev, &lcd_trans->base, portMAX_DELAY);
        ESP_GOTO_ON_ERROR(ret, err, TAG, "spi transmit (queue) color failed");
        spi_panel_io->num_trans_inflight++;

        // move on to the next chunk
        color = (const uint8_t *)color + chunk_size;
        color_size -= chunk_size;
    } while (color_size > 0); // continue while we have remaining data to transmit]=])

    set(corrected "${original}")
    string(REPLACE "${field_old}" "${field_new}" step1 "${corrected}")
    if(step1 STREQUAL corrected)
        message(WARNING "display_service: esp_lcd_panel_io_spi.c lacks SPI color transfer chunking, "
                        "but patch anchors did not match (${source}); skipping patch.")
        return()
    endif()
    string(REPLACE "${init_old}" "${init_new}" step2 "${step1}")
    if(step2 STREQUAL step1)
        message(WARNING "display_service: esp_lcd_panel_io_spi.c lacks SPI color transfer chunking, "
                        "but patch anchors did not match (${source}); skipping patch.")
        return()
    endif()
    string(REPLACE "${tx_old}" "${tx_new}" step3 "${step2}")
    if(step3 STREQUAL step2)
        message(WARNING "display_service: esp_lcd_panel_io_spi.c lacks SPI color transfer chunking, "
                        "but patch anchors did not match (${source}); skipping patch.")
        return()
    endif()
    set(corrected "${step3}")

    set(patched "${CMAKE_BINARY_DIR}/display_service_patch/esp_lcd_panel_io_spi.c")
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/display_service_patch")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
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
    list(REMOVE_ITEM sources "${source}" "spi/esp_lcd_panel_io_spi.c")
    set_property(TARGET ${lcd_lib} PROPERTY SOURCES "${sources};${patched}")
    message(STATUS "display_service: patched esp_lcd_panel_io_spi.c to restore SPI color transfer chunking")
endfunction()
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL display_service_fix_spi_lcd_tx_chunk)
