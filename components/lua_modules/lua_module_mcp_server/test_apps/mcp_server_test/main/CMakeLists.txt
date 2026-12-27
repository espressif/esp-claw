idf_component_register(
    SRCS "mcp_server_fake.c" "mcp_server_test.c" "test_server.c" "test_tools.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES claw_lua_runtime claw_test_runner claw_utils cjson esp_http_server esp_netif esp_timer lua_module_app
                  espressif__mdns lua_module_mcp_server lua_module_runtime lua_module_thread mcp_mdns unity
    WHOLE_ARCHIVE
)

# The fakes replace the HTTP socket layer, mDNS and two OS hooks; the server, protocol, SDK and App registry stay intact.
set(fake_symbols httpd_start httpd_stop httpd_register_uri_handler httpd_req_get_hdr_value_len httpd_req_get_hdr_value_str
    httpd_req_recv httpd_resp_set_status httpd_resp_set_type httpd_resp_set_hdr httpd_resp_send mdns_init mdns_free
    mdns_hostname_set mdns_instance_name_set mdns_service_add mdns_service_remove mdns_query_ptr mdns_query_results_free
    rename esp_timer_get_time)
foreach(symbol ${fake_symbols})
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
