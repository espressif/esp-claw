idf_component_register(SRCS "fatfs_time.c")

# Replace ESP-IDF's FATFS get_fattime(); -u keeps the wrapper linked from this static library.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=get_fattime" "-u __wrap_get_fattime")
