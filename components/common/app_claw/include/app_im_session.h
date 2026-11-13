#pragma once
#include "claw_im_session.h"
claw_im_session_handle_t app_im_session_get(void);
claw_im_catalog_handle_t app_im_catalog_get(void);
esp_err_t app_im_session_create(claw_agent_service_handle_t agent, const char *catalog_path);
esp_err_t app_im_session_delete(void);
