#include "claw_im_wechat_download.h"
#include "claw_im_attachment.h"
#include "claw_paths.h"
#include "esp_http_client.h"
#include <openssl/evp.h>
#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static const char *root;
static char path[256];
static unsigned char *plain, *wire;
static size_t plain_size, wire_size, largest;
static int budget = -1, active, calls, mode;
static bool allocation_failed, cancelled;
static int64_t now = 1000000;
extern int host_aes_failure;
void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t s);
void *__real_realloc(void *p, size_t n);
static bool allocation(size_t n)
{
    if (n > largest)
        largest = n;
    if (budget < 0)
        return true;
    if (budget--)
        return true;
    allocation_failed = true;
    return false;
}
void *__wrap_malloc(size_t n)
{
    return allocation(n) ? __real_malloc(n) : NULL;
}
void *__wrap_calloc(size_t n, size_t s)
{
    return allocation(n * s) ? __real_calloc(n, s) : NULL;
}
void *__wrap_realloc(void *p, size_t n)
{
    return allocation(n) ? __real_realloc(p, n) : NULL;
}
const char *claw_paths_get(claw_path_root_t type)
{
    return type == CLAW_PATH_DATA ? root : NULL;
}
int64_t esp_timer_get_time(void)
{
    return now;
}
uint32_t esp_random(void)
{
    static uint32_t value = 1;
    return value++;
}
const char *esp_err_to_name(esp_err_t e)
{
    (void)e;
    return "host-error";
}
static bool stop(void *ctx)
{
    (void)ctx;
    return cancelled;
}
static const claw_im_gateway_control_t control = {.stop_requested = stop};
enum { GOOD, BAD_STATUS, EMPTY, TRUNCATED, CANCEL_BODY, EXPIRE_BODY, FALLBACK, FALLBACK_EXPIRE, INCOMPLETE };
struct host_http_t {
    esp_http_client_config_t config;
    size_t read, total;
    bool closed, complete, fallback;
};
static void old_file(void)
{
    FILE *f = fopen(path, "wb");
    assert(f);
    assert(fwrite("old", 1, 3, f) == 3);
    assert(!fclose(f));
}
static void unchanged(void)
{
    char bytes[4] = {0};
    FILE *f = fopen(path, "rb");
    assert(f);
    assert(fread(bytes, 1, sizeof(bytes), f) == 3 && !memcmp(bytes, "old", 3));
    fclose(f);
}
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *c)
{
    assert(c->method == HTTP_METHOD_GET && c->disable_auto_redirect && c->crt_bundle_attach && c->timeout_ms > 0 &&
           c->timeout_ms <= 2000);
    esp_http_client_handle_t h = __real_calloc(1, sizeof(*h));
    assert(h);
    h->config = *c;
    h->fallback = !strcmp(c->url, "https://cdn.test/fallback");
    if (h->fallback)
        unchanged();
    h->total = mode == EMPTY ? 0 : mode == TRUNCATED ? wire_size - 1 : wire_size;
    active++;
    return h;
}
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t h)
{
    free(h);
    active--;
    return ESP_OK;
}
esp_err_t esp_http_client_close(esp_http_client_handle_t h)
{
    if (!h->closed) {
        h->closed = true;
        esp_http_client_event_t e = {
            .client = h, .user_data = h->config.user_data, .event_id = HTTP_EVENT_DISCONNECTED};
        assert(h->config.event_handler(&e) == ESP_OK);
    }
    return ESP_OK;
}
esp_err_t esp_http_client_set_timeout_ms(esp_http_client_handle_t h, int ms)
{
    (void)h;
    assert(ms > 0 && ms <= 2000);
    return ESP_OK;
}
esp_err_t esp_http_client_set_header(esp_http_client_handle_t h, const char *k, const char *v)
{
    (void)h;
    (void)k;
    (void)v;
    abort();
}
esp_err_t esp_http_client_open(esp_http_client_handle_t h, int size)
{
    (void)h;
    assert(!size);
    calls++;
    return ESP_OK;
}
int esp_http_client_write(esp_http_client_handle_t h, const char *b, int n)
{
    (void)h;
    (void)b;
    (void)n;
    abort();
}
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t h)
{
    if (mode == EMPTY)
        h->complete = true;
    if (mode == FALLBACK_EXPIRE)
        now += h->fallback ? 10000000 : 25000000;
    return h->total;
}
int esp_http_client_read(esp_http_client_handle_t h, char *out, int size)
{
    (void)out;
    assert(!h->closed && size == 2048);
    if (h->read == h->total)
        return 0;
    size_t n = h->total - h->read;
    if (n > 997)
        n = 997; // Unaligned encrypted blocks across SDK events.
    if (mode == CANCEL_BODY)
        cancelled = true;
    if (mode == EXPIRE_BODY)
        now += 31000000;
    esp_http_client_event_t e = {.client = h,
                                 .user_data = h->config.user_data,
                                 .event_id = HTTP_EVENT_ON_DATA,
                                 .data = wire + h->read,
                                 .data_len = (int)n};
    (void)h->config.event_handler(&e); // Errors must close the transport even when the SDK ignores this return.
    h->read += n;
    if (h->read == h->total && mode != INCOMPLETE)
        h->complete = true;
    return n;
}
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t h)
{
    return h->complete;
}
int esp_http_client_get_status_code(esp_http_client_handle_t h)
{
    return mode == BAD_STATUS || ((mode == FALLBACK || mode == FALLBACK_EXPIRE) && !h->fallback) ? 403 : 200;
}
static const unsigned char key[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
static void make_wire(size_t size, bool encrypted)
{
    free(plain);
    free(wire);
    plain_size = size;
    plain = __real_malloc(size + 1);
    wire = __real_malloc(size + 32);
    assert(plain && wire);
    for (size_t i = 0; i < size; i++)
        plain[i] = i % 251;
    if (!encrypted) {
        memcpy(wire, plain, size);
        wire_size = size;
        return;
    }
    EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new();
    assert(c);
    assert(EVP_EncryptInit_ex(c, EVP_aes_128_ecb(), NULL, key, NULL) == 1);
    int first, last;
    assert(EVP_EncryptUpdate(c, wire, &first, plain, size) == 1);
    assert(EVP_EncryptFinal_ex(c, wire + first, &last) == 1);
    wire_size = first + last;
    EVP_CIPHER_CTX_free(c);
}
static void no_temporaries(void)
{
    DIR *d = opendir(root);
    assert(d);
    struct dirent *entry;
    while ((entry = readdir(d)))
        assert(strncmp(entry->d_name, ".im-", 4));
    closedir(d);
}
static esp_err_t download(bool encrypted, size_t maximum)
{
    size_t size = 123;
    old_file();
    esp_err_t err = claw_im_wechat_download_file(
        &(claw_im_wechat_download_config_t){.url = "https://cdn.test/download",
                                            .fallback_url = "https://cdn.test/fallback",
                                            .path = path,
                                            .aes_key_base64 = encrypted ? "AAECAwQFBgcICQoLDA0ODw==" : NULL,
                                            .max_plaintext_bytes = maximum,
                                            .control = &control},
        &size);
    if (err == ESP_OK) {
        assert(size == plain_size);
        FILE *f = fopen(path, "rb");
        assert(f);
        unsigned char buf[1024];
        size_t at = 0;
        while (at < size) {
            size_t n = size - at;
            if (n > sizeof(buf))
                n = sizeof(buf);
            assert(fread(buf, 1, n, f) == n && !memcmp(buf, plain + at, n));
            at += n;
        }
        assert(fgetc(f) == EOF);
        fclose(f);
    } else {
        assert(!size);
        unchanged();
    }
    assert(!active);
    no_temporaries();
    return err;
}
static esp_err_t ignores_writer_error(claw_im_attachment_write_fn write, void *write_ctx, void *ctx)
{
    (void)ctx;
    assert(write(NULL, 1, write_ctx) == ESP_ERR_INVALID_ARG);
    return ESP_OK;
}
int main(int argc, char **argv)
{
    assert(argc == 2);
    root = argv[1];
    snprintf(path, sizeof(path), "%s/media.bin", root);
    const size_t sizes[] = {0, 1, 15, 16, 17, 1024, 2048, 200003};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(*sizes); i++) {
        make_wire(sizes[i], true);
        largest = 0;
        assert(download(true, sizes[i] ? sizes[i] : 1) == ESP_OK && largest < 8192);
    }
    make_wire(200003, false);
    assert(download(false, 200003) == ESP_OK);
    make_wire(200003, true);
    for (mode = BAD_STATUS; mode <= INCOMPLETE; mode++) {
        calls = 0;
        esp_err_t err = download(true, 200003);
        if (mode == FALLBACK)
            assert(err == ESP_OK && calls == 2);
        else
            assert(err != ESP_OK);
        if (mode == TRUNCATED || mode == CANCEL_BODY || mode == EXPIRE_BODY)
            assert(calls == 1);
        cancelled = false;
        now = 1000000;
    }
    mode = GOOD;
    calls = 0;
    assert(download(true, 200002) == ESP_ERR_INVALID_SIZE && calls == 1);
    // Force a last plaintext block with padding 0; earlier plaintext must never replace the old file.
    unsigned char zero[16] = {0};
    EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new();
    assert(c);
    assert(EVP_EncryptInit_ex(c, EVP_aes_128_ecb(), NULL, key, NULL) == 1 && EVP_CIPHER_CTX_set_padding(c, 0) == 1);
    int length;
    assert(EVP_EncryptUpdate(c, wire + wire_size - 16, &length, zero, 16) == 1 && length == 16);
    EVP_CIPHER_CTX_free(c);
    calls = 0;
    assert(download(true, 200003) == ESP_ERR_INVALID_RESPONSE && calls == 1);
    make_wire(200003, true);
    for (int point = 0; point < 20; point++) {
        budget = point;
        allocation_failed = false;
        calls = 0;
        esp_err_t err = download(true, 200003);
        budget = -1;
        if (allocation_failed)
            assert(err == ESP_ERR_NO_MEM && calls <= 1);
        else {
            assert(err == ESP_OK);
            break;
        }
    }
    host_aes_failure = 2;
    calls = 0;
    assert(download(true, 200003) == ESP_FAIL && calls == 1);
    host_aes_failure = 0;
    size_t bytes = 1;
    old_file();
    assert(claw_im_attachment_save_stream(
               &(claw_im_attachment_stream_config_t){.path = path, .produce = ignores_writer_error}, &bytes) ==
               ESP_ERR_INVALID_ARG &&
           !bytes);
    unchanged();
    no_temporaries();
    assert(claw_im_wechat_download_file(&(claw_im_wechat_download_config_t){.url = "https://cdn.test/download",
                                                                            .path = path,
                                                                            .aes_key_base64 = "broken"},
                                        &bytes) != ESP_OK &&
           !bytes);
    unchanged();
    no_temporaries();
    assert(claw_im_wechat_download_file(
               &(claw_im_wechat_download_config_t){.url = "https://cdn.test/download", .path = "/outside.bin"},
               &bytes) == ESP_ERR_INVALID_ARG &&
           !bytes);
    assert(claw_im_wechat_download_file(
               &(claw_im_wechat_download_config_t){
                   .url = "https://cdn.test/download", .path = path, .max_plaintext_bytes = 16 * 1024 * 1024 + 1},
               &bytes) == ESP_ERR_INVALID_ARG &&
           !bytes);
    free(plain);
    free(wire);
    unlink(path);
    puts("WeChat streaming download tests passed");
    return 0;
}
