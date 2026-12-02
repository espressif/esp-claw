# espressif/esp_new_jpeg ships chip libraries only. On linux every codec call fails, so JPEG cases stay chip-only.
idf_component_register(SRCS "esp_new_jpeg_linux.c" INCLUDE_DIRS "include")
