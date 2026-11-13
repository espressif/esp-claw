#pragma once
#include "claw_im_session_command.h"
esp_err_t claw_im_session_command_run(claw_im_session_handle_t session, claw_agent_service_handle_t service,
    const claw_execution_context_t *ctx, const char *message, char *output, size_t output_size);
