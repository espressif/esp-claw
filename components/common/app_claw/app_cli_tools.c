// Bounded, side-effect-free CLI diagnostics with explicit per-call output streams.
#include "app_cli_tools.h"
#include "lua_module_cli.h"
#include "claw_version.h"
#include "esp_heap_caps.h"

#define APP_CLI_MAX_COMMANDS 8
#define APP_CLI_OUTPUT_BYTES 4096
static int cli_version(lua_cli_call_handle_t call, int argc, const char *const *argv, void *ctx)
{
    (void)argv;
    (void)ctx;
    if (argc != 1)
        return 2;
    return fprintf(lua_cli_call_output(call), "ESP-Claw %s (%s)\n", claw_get_version(), claw_get_git_version()) < 0 ? 1
                                                                                                                    : 0;
}
static int cli_memory(lua_cli_call_handle_t call, int argc, const char *const *argv, void *ctx)
{
    (void)argv;
    (void)ctx;
    if (argc != 1)
        return 2;
    return fprintf(lua_cli_call_output(call), "internal_free=%zu psram_free=%zu bytes\n",
                   heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                   heap_caps_get_free_size(MALLOC_CAP_SPIRAM)) < 0
               ? 1
               : 0;
}
esp_err_t app_cli_tools_register(claw_lua_runtime_handle_t runtime)
{
    const lua_cli_config_t config = {.max_commands = APP_CLI_MAX_COMMANDS, .max_output_bytes = APP_CLI_OUTPUT_BYTES};
    lua_cli_handle_t module;
    esp_err_t err = lua_module_cli_register(runtime, &config, &module);
    const lua_cli_command_t version = {
        .name = "version", .description = "Firmware version", .usage = "version", .execute = cli_version};
    const lua_cli_command_t memory = {
        .name = "memory", .description = "Free internal and PSRAM memory", .usage = "memory", .execute = cli_memory};
    if (err == ESP_OK)
        err = lua_cli_register_command(module, &version);
    if (err == ESP_OK)
        err = lua_cli_register_command(module, &memory);
    return err;
}
