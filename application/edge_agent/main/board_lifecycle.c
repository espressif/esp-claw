#include "board_lifecycle.h"
__attribute__((weak)) esp_err_t edge_agent_board_start(void) { return ESP_OK; }
__attribute__((weak)) esp_err_t edge_agent_board_ready(void) { return ESP_OK; }
