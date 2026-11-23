# MCP Lua point

This network-only application composes its objects directly in `main/main.c`: a Lua runtime with the `thread`, `json`, `storage`, `runtime` and `mcp_server` modules, mDNS discovery and the MCP service. It has no capability registry. The six explicitly registered MCP exports execute packaged Lua scripts.

The `system` FAT partition is mounted read-only at `/system`; it contains the MCP wrappers, built-in Lua libraries and generated documentation. The independent writable `storage` partition is the DATA root. Runtime code resolves it through `claw_paths` or `storage.get_root_dir()`. The partition layout has changed: back up DATA and NVS before flashing this version. Mount failure does not format DATA.

From this directory, export ESP-IDF and select a supported board before building. For the shared S3 DevKit configuration:

```sh
. "$IDF_PATH/export.sh"
idf.py bmgr -c ../edge_agent/boards -b esp32_S3_DevKitC_1
idf.py build
```

Use `idf.py menuconfig` for Wi-Fi, MCP transport and Lua module options. The generated board defaults select the flash-size partition table. Default settings disable IM channels, scheduler, time sync, the display UI and media modules; MCP service allocation is enabled. `main.c` registers exports before starting the native MCP server. No board peripherals are initialized by this application's main function.

| Export | String properties |
| --- | --- |
| `lua.run_script` | `path`, `args`, `timeout_ms` |
| `lua.run_script_async` | `path`, `args`, `timeout_ms`, `name`, `exclusive`, `replace` |
| `lua.list_async_jobs` | `status` |
| `lua.get_async_job` | `job_id` or `name` |
| `lua.stop_async_job` | `job_id` or `name`, `wait_ms` |
| `lua.stop_all_async_jobs` | `exclusive`, `wait_ms` |

All exported properties are strings. `args` contains JSON text. Relative script paths resolve under DATA `scripts/`; absolute paths must stay under SYSTEM/DATA. Provision user scripts in the DATA image or writable filesystem before calling them. These names are application-specific MCP exports, separate from the Agent's `lua_exec/lua_run/lua_jobs/lua_stop` tools.

MCP requests run under their native session identity. Jobs and descendants inherit the request deadline (these exports cap it at 120 seconds); `timeout_ms="0"` cannot extend the parent deadline. Async success means accepted, not completed. Stop requests are cooperative. Results are structured values or bounded result-file references, with logs separate. Do not retry an entire script after uncertain side effects or result delivery failure.

Detailed service and Lua API contracts live in `components/lua_modules/lua_module_mcp_server/src/native_native.md`, `components/lua_modules/lua_module_mcp_server/README.md`, and `components/lua_modules/lua_module_thread/README.md`. The firmware build does not verify actual Wi-Fi/MCP interoperability; test that on the target device before deployment.
