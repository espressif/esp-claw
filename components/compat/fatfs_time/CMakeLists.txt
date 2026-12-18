idf_component_register(SRCS "fatfs_time.c")

# Replace ESP-IDF's FATFS get_fattime(); -u keeps the wrapper linked from this static library.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=get_fattime" "-u __wrap_get_fattime")

if(CONFIG_LIBC_NEWLIB)
    # Isolate newlib's env lock from s_common_recursive_mutex shared with stdio __sfp_lock.
    target_link_libraries(${COMPONENT_LIB} INTERFACE
        "-Wl,--wrap=__env_lock" "-u __wrap___env_lock"
        "-Wl,--wrap=__env_unlock" "-u __wrap___env_unlock")
endif()
