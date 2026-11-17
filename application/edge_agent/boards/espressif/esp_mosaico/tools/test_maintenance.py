#!/usr/bin/env python3
"""Exercise the actual board maintenance callback without accessing a device."""
from pathlib import Path
import subprocess
import tempfile

BOARD = Path(__file__).resolve().parents[1]
APP = BOARD.parents[2]
REPO = APP.parents[1]
UTILS = BOARD / '.deps/esp-mosaico-utils'
TEST = r'''
#include <assert.h>
#include <string.h>
#include "esp_iris.h"
#include "board_lifecycle.h"
#include "mosaico_diagnostics.h"
#include "nvs.h"
static esp_iris_rpc_handler_t callback;
static int opened, erased, committed, closed, restarted, healthy;
static int fail_commit;
esp_err_t esp_iris_rpc_register(uint16_t service, uint16_t method, esp_iris_rpc_handler_t handler, void *ctx) {
 assert(service == 0x434c && method == 1 && !ctx); callback = handler; return ESP_OK;
}
void iris_ota_support_start(void) {}
esp_err_t mosaico_diagnostics_create(const mosaico_diagnostics_config_t *config,
                                    mosaico_diagnostics_handle_t *out) {
 assert(config && config->service_id == 0x434c && config->stack_capture_bytes == 32768);
 *out = (mosaico_diagnostics_handle_t)config; return ESP_OK;
}
esp_err_t esp_iris_mark_healthy(void) { ++healthy; return ESP_OK; }
esp_err_t esp_iris_schedule_restart(uint32_t delay) { assert(delay == 500); ++restarted; return ESP_OK; }
esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *out) {
 assert(!strcmp(name,"app") && mode == NVS_READWRITE); ++opened; *out=7; return ESP_OK;
}
esp_err_t nvs_erase_all(nvs_handle_t h) { assert(h==7); ++erased; return ESP_OK; }
esp_err_t nvs_commit(nvs_handle_t h) { assert(h==7); ++committed; return fail_commit ? ESP_FAIL : ESP_OK; }
void nvs_close(nvs_handle_t h) { assert(h==7); ++closed; }
int main(void) {
 assert(edge_agent_board_start() == ESP_OK && callback && !healthy);
 size_t size=999;
 esp_iris_rpc_request_t req = {0};
 assert(callback(&req,NULL,0,&size,NULL)==ESP_ERR_INVALID_ARG);
 req.payload=(const uint8_t *)"wrong";req.payload_size=5;
 assert(callback(&req,NULL,0,&size,NULL)==ESP_ERR_INVALID_ARG && !opened);
 req.payload=(const uint8_t *)"reset-esp-claw-config";req.payload_size=strlen((const char *)req.payload);
 fail_commit=1;
 assert(callback(&req,NULL,0,&size,NULL)==ESP_FAIL && !restarted && closed==1);
 fail_commit=0;
 assert(callback(&req,NULL,0,&size,NULL)==ESP_OK && restarted==1 && size==0);
 assert(opened==2 && erased==2 && committed==2 && closed==2 && !healthy);
 assert(edge_agent_board_ready()==ESP_OK && healthy==1);
}
'''
with tempfile.TemporaryDirectory() as directory:
    root=Path(directory)
    (root/'sdkconfig.h').write_text('#define CONFIG_ESP_BOARD_ESP_MOSAICO 1\n#define CONFIG_ESP_IRIS_TRANSPORT_USB 1\n')
    (root/'nvs.h').write_text('#pragma once\n#include "esp_err.h"\ntypedef unsigned nvs_handle_t;\n#define NVS_READWRITE 1\nesp_err_t nvs_open(const char *,int,nvs_handle_t *);\nesp_err_t nvs_erase_all(nvs_handle_t);\nesp_err_t nvs_commit(nvs_handle_t);\nvoid nvs_close(nvs_handle_t);\n')
    (root/'test.c').write_text(TEST)
    includes=[root,APP/'main',BOARD/'components/mosaico_integration',REPO/'components/runtime/claw_lua_runtime/test_host/include',
              UTILS/'ESP-Iris/components/esp_iris/include',UTILS/'mosaico-tools/components/esp_mosaico_app_recovery/include']
    subprocess.run(['cc','-std=c11','-Wall','-Werror','-fsanitize=address,undefined',
                    *['-I'+str(p) for p in includes],str(root/'test.c'),
                    str(BOARD/'components/mosaico_integration/mosaico_integration.c'),'-o',str(root/'test')],check=True)
    subprocess.run([str(root/'test')],check=True)
print('Board maintenance confirmation, namespace scope, failure cleanup and health gate: PASS')
