/* Board-local adapter for the pinned Iris VFS and IDF 6.2 RISC-V unwinder.
 * The RPCs deliberately avoid the Agent, HTTP server, Lua and LVGL locks. */
#include "mosaico_diagnostics.h"
#include "esp_iris.h"
#include "esp_debug_helpers.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "cJSON.h"
#include "sdkconfig.h"
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/reent.h>

#if !CONFIG_LIBC_NEWLIB || !CONFIG_ESP_IRIS_USB_EARLY_LOGS || !CONFIG_ESP_SYSTEM_USE_FRAME_POINTER
#error "Mosaico diagnostics require newlib, Iris early capture and frame-pointer unwinding"
#endif
#if !CONFIG_ESP_CONSOLE_UART_DEFAULT || !CONFIG_ESP_CONSOLE_SECONDARY_NONE
#error "ROM capture restores Mosaico's default UART ROM console and owns channel 2"
#endif

#define TASKS_METHOD 2
#define STACKS_METHOD 3
#define STACK_READ_METHOD 4
#define MAX_TASKS 96
#define TASK_RESERVE 8
#define TASK_PAGE 8
#define MAX_CAPTURE_BYTES (64 * 1024)
#define CAPTURE_STACK_BYTES 8192
#define CAPTURE_TASK_PRIORITY 5
#define BACKTRACE_DEPTH 16
#define CAPTURE_READ_REQUEST_BYTES 8
#define LOG_LINE_BUFFER_BYTES 256
#define INTERNAL_MEMORY (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
// These two paths are the VFS contract of the utils revision in utils.lock.json.
#define IRIS_STDOUT_PATH "/dev/iris/stdout"
#define IRIS_STDERR_PATH "/dev/iris/stderr"

struct mosaico_diagnostics_t {
    uint16_t service_id;
    unsigned registered;
    size_t capture_capacity, capture_size;
    uint32_t generation;
    esp_err_t capture_error;
    bool busy, truncated;
    uint8_t *capture;
    SemaphoreHandle_t mutex;
    cJSON *task_items;
    uint32_t task_generation;
    uint64_t task_runtime, task_uptime;
    FILE *output, *error_output;
    char output_buffer[LOG_LINE_BUFFER_BYTES];
    char error_buffer[LOG_LINE_BUFFER_BYTES];
    FILE *global_output, *global_error, *main_output, *main_error;
    vprintf_like_t previous_logger;
};
// Global entry points borrow the single board-owned object. No independent state.
static mosaico_diagnostics_handle_t s_log_owner;
static DRAM_ATTR mosaico_diagnostics_handle_t s_rom_owner;
static DRAM_ATTR portMUX_TYPE s_rom_lock = portMUX_INITIALIZER_UNLOCKED;
static DRAM_ATTR const char s_frame_format[] = " 0x%08x:0x%08x";

static int log_vprintf(const char *format, va_list args)
{
    // A persistent FILE, not the calling task's stdout. FILE locking serializes
    // formatters; the Iris VFS copies into its bounded ring before returning.
    return vfprintf(s_log_owner->output, format, args);
}

static void IRAM_ATTR capture_append(const char *bytes, size_t size)
{
    portENTER_CRITICAL_ISR(&s_rom_lock);
    mosaico_diagnostics_handle_t h = s_rom_owner;
    if (h) {
        size_t available = h->capture_capacity - h->capture_size;
        size_t copy = size < available ? size : available;
        for (size_t i = 0; i < copy; i++) h->capture[h->capture_size + i] = bytes[i];
        h->capture_size += copy;
        if (copy != size) h->truncated = true;
    }
    portEXIT_CRITICAL_ISR(&s_rom_lock);
}

static void IRAM_ATTR rom_putc(char ch)
{
    capture_append(&ch, 1);
}

// IDF's documented weak frame-pointer output hook. Unlike printf, this is safe
// while both schedulers are suspended: it only copies to internal RAM.
void IRAM_ATTR esp_fp_generated_step(uint32_t pc, uint32_t sp)
{
    portENTER_CRITICAL_ISR(&s_rom_lock);
    bool capturing = s_rom_owner != NULL;
    portEXIT_CRITICAL_ISR(&s_rom_lock);
    if (!capturing) {
        esp_rom_printf(s_frame_format, (unsigned)pc, (unsigned)sp);
        return;
    }
    char line[24];
    line[0] = ' '; line[1] = '0'; line[2] = 'x';
    line[11] = ':'; line[12] = '0'; line[13] = 'x'; line[22] = '\n';
    for (unsigned i = 0; i < 8; i++) {
        unsigned low_pc = pc & 15, low_sp = sp & 15;
        line[10 - i] = low_pc < 10 ? '0' + low_pc : 'a' + low_pc - 10;
        line[21 - i] = low_sp < 10 ? '0' + low_sp : 'a' + low_sp - 10;
        pc >>= 4; sp >>= 4;
    }
    capture_append(line, 23);
}

static void capture_worker(void *arg)
{
    mosaico_diagnostics_handle_t h = arg;
    portENTER_CRITICAL(&s_rom_lock);
    s_rom_owner = h;
    portEXIT_CRITICAL(&s_rom_lock);
    // Names go through ROM channel 2; PCs/SPs through the weak hook above.
    // Suppress slow UART names during the scheduler freeze. The unwinder's
    // short "Backtrace:" labels still use its normal panic UART printer.
    esp_rom_install_channel_putc(2, rom_putc);
    esp_rom_install_channel_putc(1, NULL);
    esp_err_t result = esp_backtrace_print_all_tasks(BACKTRACE_DEPTH);
    esp_rom_install_uart_printf();
    esp_rom_install_channel_putc(2, NULL);
    portENTER_CRITICAL(&s_rom_lock);
    s_rom_owner = NULL;
    portEXIT_CRITICAL(&s_rom_lock);
    xSemaphoreTake(h->mutex, portMAX_DELAY);
    h->capture_error = result;
    h->busy = false;
    xSemaphoreGive(h->mutex);
    vTaskDeleteWithCaps(NULL);
}

static esp_err_t encode(cJSON *json, uint8_t *out, size_t capacity, size_t *size)
{
    esp_err_t result = ESP_ERR_NO_MEM;
    if (json && capacity <= INT_MAX && cJSON_PrintPreallocated(json, (char *)out, (int)capacity, false)) {
        *size = strlen((char *)out);
        result = ESP_OK;
    }
    cJSON_Delete(json);
    return result;
}

static const char *task_state(eTaskState state)
{
    switch (state) {
    case eRunning: return "running";
    case eReady: return "ready";
    case eBlocked: return "blocked";
    case eSuspended: return "suspended";
    case eDeleted: return "deleted";
    default: return "invalid";
    }
}

static esp_err_t snapshot_tasks(mosaico_diagnostics_handle_t h)
{
    UBaseType_t count = uxTaskGetNumberOfTasks();
    if (count > MAX_TASKS - TASK_RESERVE) return ESP_ERR_INVALID_SIZE;
    TaskStatus_t *tasks = heap_caps_calloc(count + TASK_RESERVE, sizeof(*tasks), INTERNAL_MEMORY);
    if (!tasks) return ESP_ERR_NO_MEM;
    configRUN_TIME_COUNTER_TYPE total = 0;
    count = uxTaskGetSystemState(tasks, count + TASK_RESERVE, &total);
    if (!count) { free(tasks); return ESP_ERR_INVALID_STATE; }
    cJSON *items = cJSON_CreateArray();
    bool ok = items != NULL;
    for (uint32_t i = 0; ok && i < count; i++) {
        cJSON *item = cJSON_CreateObject();
        ok = item && cJSON_AddNumberToObject(item, "id", tasks[i].xTaskNumber) &&
             cJSON_AddStringToObject(item, "name", tasks[i].pcTaskName) &&
             cJSON_AddStringToObject(item, "state", task_state(tasks[i].eCurrentState)) &&
             cJSON_AddNumberToObject(item, "priority", tasks[i].uxCurrentPriority) &&
             cJSON_AddNumberToObject(item, "stack_free", tasks[i].usStackHighWaterMark * sizeof(StackType_t)) &&
             cJSON_AddNumberToObject(item, "runtime", (double)tasks[i].ulRunTimeCounter);
        if (ok) cJSON_AddItemToArray(items, item); else cJSON_Delete(item);
    }
    free(tasks);
    if (!ok) { cJSON_Delete(items); return ESP_ERR_NO_MEM; }
    cJSON_Delete(h->task_items);
    h->task_items = items;
    h->task_runtime = total;
    h->task_uptime = esp_timer_get_time() / 1000;
    h->task_generation++;
    if (!h->task_generation) h->task_generation = 1;
    return ESP_OK;
}

static esp_err_t tasks_rpc(const esp_iris_rpc_request_t *request, uint8_t *out,
                           size_t capacity, size_t *size, void *ctx)
{
    // First page: empty payload or LE uint32 offset=0. Continuations contain
    // LE offset + generation, so task scheduling cannot reorder later pages.
    if (request->payload_size != 0 && request->payload_size != 4 && request->payload_size != 8)
        return ESP_ERR_INVALID_ARG;
    uint32_t offset = 0, generation = 0;
    for (unsigned i = 0; i < 4 && request->payload_size; i++) {
        offset |= (uint32_t)request->payload[i] << (8 * i);
        if (request->payload_size == 8) generation |= (uint32_t)request->payload[i + 4] << (8 * i);
    }
    mosaico_diagnostics_handle_t h = ctx;
    if (xSemaphoreTake(h->mutex, 0) != pdTRUE) return ESP_ERR_NOT_FINISHED;
    esp_err_t result = offset == 0 ? snapshot_tasks(h) : ESP_OK;
    if (result == ESP_OK && (!h->task_items || (offset && generation != h->task_generation)))
        result = ESP_ERR_INVALID_STATE;
    if (result == ESP_OK) {
        uint32_t count = cJSON_GetArraySize(h->task_items);
        if (offset > count) result = ESP_ERR_INVALID_ARG;
        else {
            uint32_t end = offset + TASK_PAGE;
            if (end > count) end = count;
            cJSON *json = cJSON_CreateObject(), *items = cJSON_CreateArray();
            bool ok = json && items;
            if (ok) {
                cJSON_AddItemToObject(json, "tasks", items);
                ok = cJSON_AddNumberToObject(json, "total", count) &&
                     cJSON_AddNumberToObject(json, "snapshot", h->task_generation) &&
                     cJSON_AddNumberToObject(json, "runtime_total", (double)h->task_runtime) &&
                     cJSON_AddNumberToObject(json, "uptime_ms", (double)h->task_uptime) &&
                     cJSON_AddNumberToObject(json, "next", end < count ? end : 0);
            } else cJSON_Delete(items);
            for (uint32_t i = offset; ok && i < end; i++) {
                cJSON *item = cJSON_Duplicate(cJSON_GetArrayItem(h->task_items, i), true);
                ok = item != NULL;
                if (ok) cJSON_AddItemToArray(items, item);
            }
            if (!ok) { cJSON_Delete(json); result = ESP_ERR_NO_MEM; }
            else {
                result = encode(json, out, capacity, size);
                if (result == ESP_OK && end == count) {
                    cJSON_Delete(h->task_items); h->task_items = NULL;
                }
            }
        }
    }
    xSemaphoreGive(h->mutex);
    return result;
}

static esp_err_t stacks_rpc(const esp_iris_rpc_request_t *request, uint8_t *out,
                            size_t capacity, size_t *size, void *ctx)
{
    mosaico_diagnostics_handle_t h = ctx;
    bool start = request->payload_size == 7 && !memcmp(request->payload, "capture", 7);
    bool release = request->payload_size == 7 && !memcmp(request->payload, "release", 7);
    if (request->payload_size && !start && !release) return ESP_ERR_INVALID_ARG;
    if (xSemaphoreTake(h->mutex, 0) != pdTRUE) return ESP_ERR_NOT_FINISHED;
    esp_err_t result = ESP_OK;
    if ((start || release) && h->busy) result = ESP_ERR_NOT_FINISHED;
    else if (start || release) {
        free(h->capture); h->capture = NULL; h->capture_size = 0; h->truncated = false;
        if (start) {
            h->capture = heap_caps_malloc(h->capture_capacity, INTERNAL_MEMORY);
            if (!h->capture) result = ESP_ERR_NO_MEM;
            else {
                h->generation++;
                if (!h->generation) h->generation = 1;
                h->busy = true; h->capture_error = ESP_ERR_NOT_FINISHED;
                if (xTaskCreatePinnedToCoreWithCaps(capture_worker, "claw_diag", CAPTURE_STACK_BYTES, h,
                    CAPTURE_TASK_PRIORITY, NULL, tskNO_AFFINITY, INTERNAL_MEMORY) != pdPASS) {
                    free(h->capture); h->capture = NULL; h->busy = false;
                    h->capture_error = result = ESP_ERR_NO_MEM;
                }
            }
        }
    }
    if (result == ESP_OK) {
        cJSON *json = cJSON_CreateObject();
        if (!json || !cJSON_AddNumberToObject(json, "generation", h->generation) ||
            !cJSON_AddBoolToObject(json, "busy", h->busy) ||
            !cJSON_AddNumberToObject(json, "bytes", h->busy ? 0 : h->capture_size) ||
            !cJSON_AddBoolToObject(json, "truncated", h->busy ? false : h->truncated) ||
            !cJSON_AddNumberToObject(json, "error", h->capture_error)) {
            cJSON_Delete(json); result = ESP_ERR_NO_MEM;
        } else result = encode(json, out, capacity, size);
    }
    xSemaphoreGive(h->mutex);
    return result;
}

static esp_err_t read_rpc(const esp_iris_rpc_request_t *request, uint8_t *out,
                          size_t capacity, size_t *size, void *ctx)
{
    if (request->payload_size != CAPTURE_READ_REQUEST_BYTES) return ESP_ERR_INVALID_ARG;
    uint32_t generation = 0, offset = 0;
    for (unsigned i = 0; i < 4; i++) {
        generation |= (uint32_t)request->payload[i] << (8 * i);
        offset |= (uint32_t)request->payload[i + 4] << (8 * i);
    }
    mosaico_diagnostics_handle_t h = ctx;
    if (xSemaphoreTake(h->mutex, 0) != pdTRUE) return ESP_ERR_NOT_FINISHED;
    esp_err_t result = ESP_ERR_INVALID_STATE;
    if (!h->busy && h->capture && generation == h->generation && offset <= h->capture_size) {
        size_t bytes = h->capture_size - offset;
        if (bytes > capacity) bytes = capacity;
        memcpy(out, h->capture + offset, bytes); *size = bytes; result = ESP_OK;
    }
    xSemaphoreGive(h->mutex);
    return result;
}

esp_err_t mosaico_diagnostics_create(const mosaico_diagnostics_config_t *config,
                                    mosaico_diagnostics_handle_t *out)
{
    if (!config || !out || !config->service_id || config->stack_capture_bytes < 4096 ||
        config->stack_capture_bytes > MAX_CAPTURE_BYTES) return ESP_ERR_INVALID_ARG;
    *out = NULL;
    if (s_log_owner) return ESP_ERR_INVALID_STATE;
    mosaico_diagnostics_handle_t h = heap_caps_calloc(1, sizeof(*h), INTERNAL_MEMORY);
    if (!h) return ESP_ERR_NO_MEM;
    h->service_id = config->service_id; h->capture_capacity = config->stack_capture_bytes;
    h->mutex = xSemaphoreCreateMutex();
    h->output = fopen(IRIS_STDOUT_PATH, "w"); h->error_output = fopen(IRIS_STDERR_PATH, "w");
    if (!h->mutex || !h->output || !h->error_output) { mosaico_diagnostics_delete(h); return ESP_ERR_NO_MEM; }
    // Unbuffered vfprintf uses newlib __sbprintf: its temporary FILE/BUFSIZ
    // lives on the calling task stack. Fixed line buffers avoid that path in
    // small sys_evt/timer stacks and remain owned until the board is stopped.
    if (setvbuf(h->output, h->output_buffer, _IOLBF, sizeof(h->output_buffer)) ||
        setvbuf(h->error_output, h->error_buffer, _IOLBF, sizeof(h->error_buffer))) {
        mosaico_diagnostics_delete(h); return ESP_FAIL;
    }
    esp_iris_rpc_handler_t handlers[] = {tasks_rpc, stacks_rpc, read_rpc};
    for (unsigned i = 0; i < sizeof(handlers) / sizeof(handlers[0]); i++) {
        esp_err_t err = esp_iris_rpc_register(h->service_id, TASKS_METHOD + i, handlers[i], h);
        if (err != ESP_OK) { mosaico_diagnostics_delete(h); return err; }
        h->registered++;
    }
    // The Iris wrapper redirects only main's _reent. Future tasks inherit the
    // GLOBAL reent, and main's cleanup would close its redirected streams.
    // Keep independent board-owned FILEs alive through the whole boot instead.
    h->global_output = _GLOBAL_REENT->_stdout; h->global_error = _GLOBAL_REENT->_stderr;
    h->main_output = stdout; h->main_error = stderr;
    _GLOBAL_REENT->_stdout = stdout = h->output;
    _GLOBAL_REENT->_stderr = stderr = h->error_output;
    s_log_owner = h;
    h->previous_logger = esp_log_set_vprintf(log_vprintf);
    *out = h;
    ESP_LOGI("claw_diag", "Cross-task log capture active; task and stack RPCs registered");
    return ESP_OK;
}

esp_err_t mosaico_diagnostics_delete(mosaico_diagnostics_handle_t h)
{
    if (!h) return ESP_OK;
    if (h->busy) return ESP_ERR_INVALID_STATE;
    if (s_log_owner == h) {
        esp_log_set_vprintf(h->previous_logger);
        _GLOBAL_REENT->_stdout = h->global_output; _GLOBAL_REENT->_stderr = h->global_error;
        stdout = h->main_output; stderr = h->main_error;
        s_log_owner = NULL;
    }
    for (unsigned i = 0; i < h->registered; i++) esp_iris_rpc_unregister(h->service_id, TASKS_METHOD + i);
    if (h->output) fclose(h->output);
    if (h->error_output) fclose(h->error_output);
    if (h->mutex) vSemaphoreDelete(h->mutex);
    cJSON_Delete(h->task_items);
    free(h->capture); free(h);
    return ESP_OK;
}
