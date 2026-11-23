function(mosaico_enable_psram_tcp_mailboxes)
    # Tick processing can touch a blocked task's queue wait list during a flash operation.
    if(NOT CONFIG_SPIRAM OR NOT CONFIG_SPI_FLASH_AUTO_SUSPEND)
        message(FATAL_ERROR "Mosaico TCP receive queues require PSRAM and SPI flash auto-suspend")
    endif()

    set(allocator "err_t mosaico_tcp_recvmbox_new(sys_mbox_t *mbox, int size)")

    # Keep the default allocator for the TCP/IP thread mailbox, which supports ISR
    # posting. Both allocators use the SDK's existing queue layout and teardown.
    set(original_allocation [=[err_t
sys_mbox_new(sys_mbox_t *mbox, int size)
{
  *mbox = (sys_mbox_t)heap_caps_malloc(sizeof(struct sys_mbox_s) + (size * sizeof(void *)), ( MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT ));]=])
    string(CONCAT psram_allocation "${allocator};\n\n" [=[static err_t
sys_mbox_new_with_caps(sys_mbox_t *mbox, int size, uint32_t caps)
{
  *mbox = (sys_mbox_t)heap_caps_malloc(sizeof(struct sys_mbox_s) + (size * sizeof(void *)), caps);]=])
    set(send_comment [=[/**
 * @brief Send message to mailbox]=])
    string(CONCAT allocators [=[err_t
sys_mbox_new(sys_mbox_t *mbox, int size)
{
  return sys_mbox_new_with_caps(mbox, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

]=] "${allocator}\n" [=[{
  return sys_mbox_new_with_caps(mbox, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

]=] "${send_comment}")
    mosaico_replace_idf_source(lwip port/freertos/sys_arch.c
        "${original_allocation}" "${psram_allocation}"
        "${send_comment}" "${allocators}")

    set(api_include [=[#include "lwip/priv/api_msg.h"]=])
    set(create_mailbox [=[  if (sys_mbox_new(&conn->recvmbox, size) != ERR_OK) {]=])
    set(create_tcp_mailbox [=[#if LWIP_TCP
  err_t mbox_err = NETCONNTYPE_GROUP(t) == NETCONN_TCP
                   ? mosaico_tcp_recvmbox_new(&conn->recvmbox, size)
                   : sys_mbox_new(&conn->recvmbox, size);
#else
  err_t mbox_err = sys_mbox_new(&conn->recvmbox, size);
#endif
  if (mbox_err != ERR_OK) {]=])
    mosaico_replace_idf_source(lwip lwip/src/api/api_msg.c
        "${api_include}" "${api_include}\n\n#if LWIP_TCP\n${allocator};\n#endif"
        "${create_mailbox}" "${create_tcp_mailbox}")
endfunction()

mosaico_enable_psram_tcp_mailboxes()
