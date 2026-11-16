# Common Gotchas

## Native services and Lua modules are configured separately

`enabled_im_channels` and native scheduler/time-sync/MCP switches control services; `enabled_lua_modules` controls module registration at boot. An empty Lua selection enables compiled available entries; `none`/`__none__` selects none. `runtime` is always present. Unknown/unavailable Lua tokens are warned and skipped; native channel tokens and service booleans are validated strictly. Lua module selections require restart. Native channel and service switches apply through the component configuration coordinator without a device restart. Search/HTTP settings saved while their Lua module is not registered remain inactive.

Adding a module requires its app registrar, discovery/selection entry, build dependency, and Kconfig option where optional. Skills load documentation; they neither enable modules nor grant permissions.

Legacy configuration is preserved and pauses runtime startup. Use `tools/lua_migration/` to preflight offline DATA and the readonly configuration selection export; do not repair migration failures by deleting user state.

## Lua driver READMEs are for agents

`components/lua_modules/lua_driver_xxx/README.md` files are agent-facing operating instructions. Keep APIs, return values, errors, native resource limits, cancellation and cleanup accurate. Module discovery is authoritative for availability; bundled documentation alone is not.

## ESP-IDF directory removal

Rust `std::fs::remove_dir_all` and `DirEntry::metadata` can pull in `lstat`, which
ESP-IDF does not export. Use the `EspIdfFs` implementation in `claw-sys`; it uses
stat on the symlink-free FATFS/SD VFS and a bounded heap traversal. Keep all four
prebuilt archives synchronized and link a firmware application after changes.

## Component configuration

Component-owned `*_settings.def` files drive C capacities/defaults/validation and generated frontend types. Register schema ownership in `application/edge_agent/components/app_config/app_config_catalog.c`; run `python3 application/edge_agent/components/app_config/tools/generate_frontend_schema.py`. New writes use per-component versioned records in NVS `app`; legacy keys are read-only fallbacks and must not be erased automatically. HTTP writes return an operation ID: acceptance is not application success.
