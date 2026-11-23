if(CONFIG_LIBC_NEWLIB)
    # Newlib holds its FILE-pool lock while fclose enters the FATFS VFS.
    # A concurrent POSIX FATFS write holds the VFS lock while get_fattime
    # calls localtime_r, which takes the environment lock. The SDK aliases
    # both Newlib locks to the same mutex, inverting the lock order.
    set(file_pool_alias [=[extern StaticSemaphore_t __attribute__((alias("s_common_recursive_mutex"))) __lock___sfp_recursive_mutex;]=])
    set(common_init "    handle = xSemaphoreCreateRecursiveMutexStatic(&s_common_recursive_mutex);")
    set(file_pool_init [=[
    handle = xSemaphoreCreateRecursiveMutexStatic(&__lock___sfp_recursive_mutex);
    assert(handle == (SemaphoreHandle_t) &__lock___sfp_recursive_mutex);]=])
    mosaico_replace_idf_source(esp_libc src/locks.c
        "${file_pool_alias}" "StaticSemaphore_t __lock___sfp_recursive_mutex;"
        "${common_init}" "${file_pool_init}\n${common_init}")
endif()
