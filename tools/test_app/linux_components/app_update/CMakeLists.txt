# espressif/mcp-c-sdk requires app_update for esp_app_desc.h, but the linux target has no app_update component.
idf_component_register(REQUIRES esp_app_format)
