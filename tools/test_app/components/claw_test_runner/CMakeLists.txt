if(IDF_TARGET STREQUAL "linux")
    set(platform_srcs "claw_test_fs_linux.c" "claw_test_heap_linux.c")
    set(platform_requires heap)
    set(heap_wraps heap_caps_aligned_alloc heap_caps_aligned_calloc)
else()
    set(platform_srcs "claw_test_fs_fatfs.c")
    set(platform_requires fatfs wear_levelling vfs)
    set(heap_wraps "")
endif()

idf_component_register(
    SRCS "claw_test_runner.c" ${platform_srcs}
    INCLUDE_DIRS "include"
    REQUIRES unity
    PRIV_REQUIRES ${platform_requires}
)

foreach(symbol ${heap_wraps})
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
