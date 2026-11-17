#include "app_im_gateway.h"
#include "claw_im_tg.h"
#include "claw_im_qq.h"
#include "claw_im_feishu.h"
#include "claw_im_wechat.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static unsigned starts[5], stops[5], sets[5], creates[5], deletes[5];
static int fail_start = -1;
int64_t esp_timer_get_time(void)
{
    return 0;
}
uint32_t claw_im_gateway_remaining_ms(const claw_im_gateway_control_t *c, uint32_t maximum)
{
    return maximum;
}
esp_err_t claw_im_tg_create(const claw_im_tg_config_t *c, claw_im_tg_handle_t *out)
{
    ++creates[0];
    *out = (void *)(size_t)1;
    return ESP_OK;
}
esp_err_t claw_im_tg_start(claw_im_tg_handle_t h)
{
    ++starts[0];
    return fail_start == 0 ? ESP_FAIL : ESP_OK;
}
esp_err_t claw_im_tg_stop(claw_im_tg_handle_t h, uint32_t ms)
{
    ++stops[0];
    return ESP_OK;
}
esp_err_t claw_im_tg_delete(claw_im_tg_handle_t h)
{
    if (h) ++deletes[0];
    return ESP_OK;
}
esp_err_t claw_im_qq_create(const claw_im_qq_config_t *c, claw_im_qq_handle_t *out)
{
    ++creates[1];
    *out = (void *)(size_t)2;
    return ESP_OK;
}
esp_err_t claw_im_qq_start(claw_im_qq_handle_t h)
{
    ++starts[1];
    return fail_start == 1 ? ESP_FAIL : ESP_OK;
}
esp_err_t claw_im_qq_stop(claw_im_qq_handle_t h, uint32_t ms)
{
    ++stops[1];
    return ESP_OK;
}
esp_err_t claw_im_qq_delete(claw_im_qq_handle_t h)
{
    if (h) ++deletes[1];
    return ESP_OK;
}
esp_err_t claw_im_feishu_create(const claw_im_feishu_config_t *c, claw_im_feishu_handle_t *out)
{
    ++creates[2];
    *out = (void *)(size_t)3;
    return ESP_OK;
}
esp_err_t claw_im_feishu_start(claw_im_feishu_handle_t h)
{
    ++starts[2];
    return fail_start == 2 ? ESP_FAIL : ESP_OK;
}
esp_err_t claw_im_feishu_stop(claw_im_feishu_handle_t h, uint32_t ms)
{
    ++stops[2];
    return ESP_OK;
}
esp_err_t claw_im_feishu_delete(claw_im_feishu_handle_t h)
{
    if (h) ++deletes[2];
    return ESP_OK;
}
esp_err_t claw_im_wechat_create(const claw_im_wechat_config_t *c, claw_im_wechat_handle_t *out)
{
    ++creates[3];
    *out = (void *)(size_t)4;
    return ESP_OK;
}
esp_err_t claw_im_wechat_start(claw_im_wechat_handle_t h)
{
    ++starts[3];
    return fail_start == 3 ? ESP_FAIL : ESP_OK;
}
esp_err_t claw_im_wechat_stop(claw_im_wechat_handle_t h, uint32_t ms)
{
    ++stops[3];
    return ESP_OK;
}
esp_err_t claw_im_wechat_delete(claw_im_wechat_handle_t h)
{
    if (h) ++deletes[3];
    return ESP_OK;
}
esp_err_t claw_im_local_create(const claw_im_local_config_t *c, claw_im_local_handle_t *out)
{
    *out = (void *)(size_t)5;
    return ESP_OK;
}
esp_err_t claw_im_local_start(claw_im_local_handle_t h)
{
    ++starts[4];
    return fail_start == 4 ? ESP_FAIL : ESP_OK;
}
esp_err_t claw_im_local_stop(claw_im_local_handle_t h, uint32_t ms)
{
    ++stops[4];
    return ESP_OK;
}
esp_err_t claw_im_local_delete(claw_im_local_handle_t h)
{
    return ESP_OK;
}
esp_err_t claw_im_tg_set_token(claw_im_tg_handle_t h, const char *v)
{
    ++sets[0];
    return ESP_OK;
}
esp_err_t claw_im_qq_set_credentials(claw_im_qq_handle_t h, const char *a, const char *b, int type)
{
    ++sets[1];
    return ESP_OK;
}
esp_err_t claw_im_feishu_set_credentials(claw_im_feishu_handle_t h, const char *a, const char *b)
{
    ++sets[2];
    return ESP_OK;
}
esp_err_t claw_im_wechat_set_client(claw_im_wechat_handle_t h, const claw_im_wechat_client_config_t *v)
{
    ++sets[3];
    return ESP_OK;
}
esp_err_t claw_im_gateway_create(const claw_im_gateway_config_t *c, claw_im_gateway_handle_t *o)
{
    *o = (void *)9;
    return ESP_OK;
}
esp_err_t claw_im_gateway_stop(claw_im_gateway_handle_t h, uint32_t ms)
{
    return ESP_OK;
}
esp_err_t claw_im_gateway_delete(claw_im_gateway_handle_t h)
{
    return ESP_OK;
}
esp_err_t claw_im_wechat_qr_create(const claw_im_wechat_qr_config_t *c, claw_im_wechat_qr_handle_t *o)
{
    *o = (void *)8;
    return ESP_OK;
}
esp_err_t claw_im_wechat_qr_stop(claw_im_wechat_qr_handle_t h, uint32_t ms)
{
    return ESP_OK;
}
esp_err_t claw_im_wechat_qr_delete(claw_im_wechat_qr_handle_t h)
{
    return ESP_OK;
}

int main(void)
{
    telegram_settings_t tg = {.telegram_enabled = "false"};
    qq_settings_t qq = {.qq_msg_type = "0", .qq_enabled = "false"};
    feishu_settings_t feishu = {.feishu_enabled = "false"};
    wechat_settings_t wechat = {.wechat_enabled = "false"};
    assert(app_im_gateway_create(NULL, NULL) == ESP_OK);
    assert(app_im_gateway_configure("im.telegram", &tg, "/data/attachments") == ESP_OK);
    assert(app_im_gateway_configure("im.qq", &qq, NULL) == ESP_OK);
    assert(app_im_gateway_configure("im.feishu", &feishu, NULL) == ESP_OK);
    assert(app_im_gateway_configure("im.wechat", &wechat, NULL) == ESP_OK);
    for (unsigned i = 0; i < 4; ++i) assert(!starts[i] && !creates[i]);
    strcpy(tg.telegram_enabled, "true"); strcpy(tg.tg_bot_token, "token");
    assert(app_im_gateway_configure("im.telegram", &tg, NULL) == ESP_OK);
    assert(starts[0] == 1 && creates[0] == 1 && !stops[0]);
    strcpy(qq.qq_enabled, "true"); strcpy(qq.qq_app_id, "id"); strcpy(qq.qq_app_secret, "secret");
    assert(app_im_gateway_configure("im.qq", &qq, NULL) == ESP_OK);
    assert(starts[1] == 1 && starts[0] == 1 && !stops[0] && !stops[1]);
    strcpy(tg.telegram_enabled, "false");
    assert(app_im_gateway_configure("im.telegram", &tg, NULL) == ESP_OK);
    assert(stops[0] == 1 && deletes[0] == 1);
    strcpy(tg.telegram_enabled, "true");
    assert(app_im_gateway_configure("im.telegram", &tg, NULL) == ESP_OK);
    assert(creates[0] == 2 && starts[0] == 2 && !stops[1]);
    strcpy(qq.qq_msg_type, "bad");
    assert(app_im_gateway_configure("im.qq", &qq, NULL) == ESP_ERR_INVALID_ARG);
    assert(!stops[1]);
    strcpy(wechat.wechat_enabled, "true"); strcpy(wechat.wechat_token, "token");
    fail_start = 3;
    assert(app_im_gateway_configure("im.wechat", &wechat, NULL) == ESP_FAIL);
    fail_start = -1;
    strcpy(wechat.wechat_enabled, "false");
    assert(app_im_gateway_configure("im.wechat", &wechat, NULL) == ESP_OK);
    assert(deletes[3] == 1 && !stops[1]);
    assert(app_im_gateway_stop(100) == ESP_OK);
    assert(app_im_gateway_delete() == ESP_OK);
    assert(app_im_gateway_get() == NULL);
    puts("PASS: inactive backends allocate nothing; targeted updates, disable/free, enable/recreate and rollback retain unrelated connections");
}
