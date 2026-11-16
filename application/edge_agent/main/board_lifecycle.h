// Optional application-board lifecycle. Defaults are no-ops on other boards.
#pragma once
#include "esp_err.h"
esp_err_t edge_agent_board_start(void);
esp_err_t edge_agent_board_ready(void);
