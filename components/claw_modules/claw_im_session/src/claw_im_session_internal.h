#pragma once
#include "claw_im_session_command.h"
#define CLAW_IM_SESSION_COMMAND_BYTES 8192
esp_err_t claw_im_session_command_run(claw_im_session_handle_t session, claw_agent_service_handle_t service,
    const claw_execution_context_t *ctx, const char *message, char *output, size_t output_size);
