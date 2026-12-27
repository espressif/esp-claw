idf_component_register(
    SRCS "im_platform_mock.c"
         "test_attachments.c"
         "test_feishu_api.c"
         "test_feishu_backend.c"
         "test_feishu_frame.c"
         "test_qq.c"
         "test_telegram.c"
         "test_wechat_api.c"
         "test_wechat_backend.c"
         "test_wechat_download.c"
         "test_wechat_http.c"
         "test_wechat_qr.c"
         "test_wechat_upload.c"
    PRIV_INCLUDE_DIRS "." "../../../src"
    PRIV_REQUIRES claw_test_runner claw_utils cjson esp_http_client esp_rom esp_timer
                  espressif__esp_websocket_client freertos lua_module_im mbedtls unity
    WHOLE_ARCHIVE
)

set(wrapped_symbols
    malloc
    calloc
    realloc
    read
    __read_chk
    open
    esp_timer_get_time
    esp_random
    esp_fill_random
    esp_err_to_name
    claw_paths_get
    claw_task_create
    claw_task_delete
    psa_crypto_init
    psa_import_key
    psa_cipher_encrypt_setup
    psa_cipher_decrypt_setup
    psa_cipher_update
    psa_cipher_abort
    psa_destroy_key
    esp_http_client_init
    esp_http_client_cleanup
    esp_http_client_close
    esp_http_client_set_timeout_ms
    esp_http_client_set_header
    esp_http_client_set_post_field
    esp_http_client_perform
    esp_http_client_get_status_code
    esp_http_client_open
    esp_http_client_write
    esp_http_client_fetch_headers
    esp_http_client_read
    esp_http_client_is_complete_data_received
    esp_websocket_client_init
    esp_websocket_register_events
    esp_websocket_client_start
    esp_websocket_client_send_bin
    esp_websocket_client_send_text
    esp_websocket_client_destroy
    claw_im_wechat_api_poll
    claw_im_wechat_api_send_text
    claw_im_wechat_api_send_image
    claw_im_wechat_download_file
)
foreach(symbol ${wrapped_symbols})
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
