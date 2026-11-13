/* Endpoint and HTTP transport tests. LLM protocol tests live in claw-api. */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "claw_endpoint.h"
#include "claw_http.h"

static int64_t now_ms;
static int64_t cancel_at;
static bool cancelled;
static unsigned http_attempts;
static unsigned acquires;
static int64_t acquire_deadline;
static bool reject_once, reject_always, fail_acquire, cancel_in_acquire;
static bool redirect_once, redirect_always, stall_retry_read;
static unsigned first_attempt_ms;
static const char *reply;
static char last_url[256], last_auth[128], last_key[128], last_version[64];
static enum { NORMAL, STALL_OPEN, STALL_WRITE, STALL_HEADERS, STALL_READ } stall;

struct mock_http_client {
    char *url;
    char auth[128], key[128], version[64];
    const char *reply;
    size_t read;
    int status;
    int timeout;
};

int64_t esp_timer_get_time(void) { return now_ms * 1000; }
const char *esp_err_to_name(esp_err_t err) { return "mock-error"; }
esp_err_t esp_crt_bundle_attach(void *ctx) { return ESP_OK; }
void vTaskDelay(uint32_t ticks)
{
    now_ms += ticks;
    if (cancel_at && now_ms >= cancel_at) cancelled = true;
}

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config)
{
    assert(config->is_async && !config->keep_alive_enable);
    struct mock_http_client *client = calloc(1, sizeof(*client));
    assert(client);
    client->url = strdup(config->url);
    client->timeout = config->timeout_ms;
    return client;
}
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client)
{
    strlcpy(last_url, client->url, sizeof(last_url));
    strlcpy(last_auth, client->auth, sizeof(last_auth));
    strlcpy(last_key, client->key, sizeof(last_key));
    strlcpy(last_version, client->version, sizeof(last_version));
    free(client->url);
    free(client);
    return ESP_OK;
}
esp_err_t esp_http_client_set_method(esp_http_client_handle_t c, int m) { return ESP_OK; }
esp_err_t esp_http_client_set_timeout_ms(esp_http_client_handle_t c, int timeout)
{
    assert(timeout > 0);
    c->timeout = timeout;
    return ESP_OK;
}
esp_err_t esp_http_client_set_header(esp_http_client_handle_t c, const char *name, const char *value)
{
    if (!strcasecmp(name, "Authorization")) strlcpy(c->auth, value, sizeof(c->auth));
    if (!strcasecmp(name, "x-api-key")) strlcpy(c->key, value, sizeof(c->key));
    if (!strcasecmp(name, "anthropic-version")) strlcpy(c->version, value, sizeof(c->version));
    return ESP_OK;
}
esp_err_t esp_http_client_open(esp_http_client_handle_t c, int size)
{
    if (stall == STALL_OPEN) return ESP_ERR_HTTP_EAGAIN;
    http_attempts++;
    if (http_attempts == 1) vTaskDelay(first_attempt_ms);
    c->status = reject_always || (reject_once && http_attempts == 1) ? 401 : 200;
    if (redirect_always || (redirect_once && http_attempts == 1)) c->status = 302;
    c->reply = c->status == 401 ? "{\"error\":{\"message\":\"rejected\"}}" : reply;
    if (c->status == 302) c->reply = "redirect response body";
    return ESP_OK;
}
esp_err_t esp_http_client_set_redirection(esp_http_client_handle_t c)
{
    free(c->url); c->url = strdup("https://redirect.test/v1/chat/completions"); return ESP_OK;
}
esp_err_t esp_http_client_close(esp_http_client_handle_t c)
{
    c->read = 0; c->status = 0; return ESP_OK;
}
int esp_http_client_write(esp_http_client_handle_t c, const char *data, int size)
{
    return stall == STALL_WRITE ? 0 : (size > 13 ? 13 : size);
}
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t c)
{
    return stall == STALL_HEADERS ? -ESP_ERR_HTTP_EAGAIN : (int64_t)strlen(c->reply);
}
int esp_http_client_read(esp_http_client_handle_t c, char *data, int size)
{
    if (stall == STALL_READ || (stall_retry_read && http_attempts > 1)) return -ESP_ERR_HTTP_EAGAIN;
    size_t count = strlen(c->reply) - c->read;
    if (count > (size_t)size) count = size;
    memcpy(data, c->reply + c->read, count);
    c->read += count;
    return count;
}
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t c)
{
    /* Simulate fetch_headers reading the complete response into the SDK cache.
     * The transport must still drain it, even though this predicate is true. */
    return stall != STALL_READ && !(stall_retry_read && http_attempts > 1);
}
int esp_http_client_get_status_code(esp_http_client_handle_t c) { return c->status; }

typedef struct { uint32_t generation; } dynamic_t;
static bool dynamic_configured(const claw_endpoint_config_t *config) { return true; }
static esp_err_t dynamic_create(const claw_endpoint_config_t *config, void **out)
{
    dynamic_t *ctx = calloc(1, sizeof(*ctx));
    assert(ctx);
    ctx->generation = 1;
    *out = ctx;
    return ESP_OK;
}
static esp_err_t dynamic_acquire(void *ctx, const claw_endpoint_request_t *request, claw_endpoint_resolved_t *out)
{
    dynamic_t *state = ctx;
    if (acquires++) assert(request->deadline_ms == acquire_deadline);
    else acquire_deadline = request->deadline_ms;
    char key[32];
    snprintf(key, sizeof(key), "dynamic-%u", state->generation);
    assert(claw_endpoint_resolved_set_url(out, "https://dynamic.test/v1") == ESP_OK);
    assert(claw_endpoint_resolved_add_header(out, "X-API-Key", key) == ESP_OK);
    out->credential_id = state->generation;
    if (cancel_in_acquire) cancelled = true;
    return fail_acquire ? ESP_FAIL : ESP_OK;
}
static bool dynamic_report(void *ctx, const claw_endpoint_resolved_t *resolved, claw_endpoint_outcome_t outcome)
{
    dynamic_t *state = ctx;
    if (outcome != CLAW_ENDPOINT_OUTCOME_REJECTED) return false;
    if (state->generation == resolved->credential_id) state->generation++;
    return true;
}
static const claw_endpoint_provider_ops_t dynamic_ops = {
    .is_configured = dynamic_configured, .create = dynamic_create,
    .acquire = dynamic_acquire, .report = dynamic_report, .destroy = free,
};
static void reset(void)
{
    now_ms = cancel_at = acquire_deadline = 0;
    cancelled = reject_once = reject_always = fail_acquire = cancel_in_acquire = false;
    redirect_once = redirect_always = stall_retry_read = false;
    first_attempt_ms = 0;
    http_attempts = acquires = 0;
    stall = NORMAL;
    reply = "{\"ok\":true}";
    last_url[0] = last_auth[0] = last_key[0] = last_version[0] = 0;
}
static claw_endpoint_handle_t dynamic_endpoint(void)
{
    claw_endpoint_handle_t endpoint = NULL;
    assert(claw_endpoint_create("test-dynamic", &(claw_endpoint_config_t){0}, &endpoint) == ESP_OK);
    return endpoint;
}

static bool is_cancelled(void *ctx) { return cancelled; }

static void test_static_auth(void)
{
    const char *schemes[] = {"bearer", "api-key", "none"};
    for (size_t i = 0; i < 3; i++) {
        reset();
        char key[] = "secret", url[] = "https://static.test/v1";
        claw_endpoint_config_t config = {.base_url=url, .api_key=i==2?NULL:key, .auth_type=schemes[i]};
        claw_endpoint_handle_t endpoint = NULL;
        assert(claw_endpoint_create(NULL, &config, &endpoint) == ESP_OK);
        key[0] = url[0] = 'X';
        claw_endpoint_request_t request;
        claw_endpoint_request_init(&request, 100, is_cancelled, NULL);
        claw_endpoint_resolved_t resolved = {0};
        assert(claw_endpoint_acquire(endpoint, &request, &resolved) == ESP_OK);
        assert(!strcmp(resolved.url,"https://static.test/v1"));
        assert(resolved.header_count == (i==2?0:1));
        if (i<2) assert(!strcmp(resolved.headers[0].value,i==0?"Bearer secret":"secret"));
        claw_endpoint_resolved_free(&resolved);
        claw_endpoint_delete(endpoint);
    }
    claw_endpoint_handle_t endpoint = NULL;
    assert(claw_endpoint_create(NULL, &(claw_endpoint_config_t){.base_url="https://test",.api_key="key",.auth_type="invalid"}, &endpoint) == ESP_ERR_INVALID_ARG);
    assert(!endpoint);
}

static void test_dynamic_ownership_and_deadline(void)
{
    reset();
    claw_endpoint_handle_t endpoint = dynamic_endpoint();
    claw_endpoint_request_t request;
    claw_endpoint_request_init(&request, 20, is_cancelled, NULL);
    claw_endpoint_resolved_t resolved = {0};
    assert(claw_endpoint_acquire(endpoint,&request,&resolved) == ESP_OK);
    assert(!strcmp(resolved.headers[0].value,"dynamic-1"));
    assert(!claw_endpoint_report(endpoint,&resolved,CLAW_ENDPOINT_OUTCOME_ACCEPTED));
    assert(claw_endpoint_report(endpoint,&resolved,CLAW_ENDPOINT_OUTCOME_REJECTED));
    claw_endpoint_resolved_free(&resolved);
    assert(claw_endpoint_acquire(endpoint,&request,&resolved) == ESP_OK);
    assert(!strcmp(resolved.headers[0].value,"dynamic-2"));
    claw_endpoint_resolved_free(&resolved);
    cancelled = true;
    assert(claw_endpoint_acquire(endpoint,&request,&resolved) == CLAW_ENDPOINT_ERR_CANCELLED);
    assert(!resolved.url && !resolved.header_count);
    cancelled = false; now_ms = 20;
    assert(claw_endpoint_acquire(endpoint,&request,&resolved) == ESP_ERR_TIMEOUT);
    now_ms = 0; fail_acquire = true;
    assert(claw_endpoint_acquire(endpoint,&request,&resolved) == ESP_FAIL);
    assert(!resolved.url && !resolved.header_count);
    claw_endpoint_delete(endpoint);
}

static esp_err_t receive(const char *data, size_t size, void *ctx)
{
    size_t *received = ctx;
    *received += size;
    return ESP_OK;
}

static void test_http_shared_deadline(void)
{
    for (int mode = NORMAL; mode <= STALL_READ; mode++) {
        reset(); stall = mode;
        esp_http_client_handle_t client = esp_http_client_init(&(esp_http_client_config_t){
            .url="https://test",.is_async=true,.keep_alive_enable=false});
        claw_endpoint_request_t request;
        claw_endpoint_request_init(&request,20,is_cancelled,NULL);
        size_t received = 0;
        esp_err_t err = claw_http_send(client,"{}",&request,receive,&received);
        if (mode == NORMAL) { assert(err == ESP_OK); assert(received == strlen(reply)); }
        else { assert(err == ESP_ERR_TIMEOUT); assert(now_ms == 20); }
        esp_http_client_cleanup(client);
    }
}

int main(void)
{
    assert(claw_endpoint_register_provider("test-dynamic",&dynamic_ops) == ESP_OK);
    test_static_auth();
    test_dynamic_ownership_and_deadline();
    test_http_shared_deadline();
    puts("PASS: endpoint ownership, static auth, dynamic refresh, cancellation and HTTP deadlines");
    return 0;
}
