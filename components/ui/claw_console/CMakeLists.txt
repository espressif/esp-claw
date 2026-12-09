set(console_io_requires "")
if(CONFIG_ESP_CONSOLE_UART)
    list(APPEND console_io_requires esp_driver_uart)
elseif(CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG)
    list(APPEND console_io_requires esp_driver_usb_serial_jtag esp_hal_usb)
elseif(CONFIG_ESP_CONSOLE_USB_CDC)
    list(APPEND console_io_requires esp_usb_cdc_rom_console)
endif()

idf_component_register(
    SRCS "src/claw_console.c" "src/claw_console_file.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES console esp_stdio log vfs claw_utils ${console_io_requires}
)
