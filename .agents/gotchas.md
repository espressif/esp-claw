# Common Gotchas

## Native services and Lua modules are configured separately

`enabled_im_channels` and native scheduler/time-sync/MCP switches control services; `enabled_lua_modules` controls module registration at boot. An empty Lua selection enables compiled available entries; `none`/`__none__` selects none. `runtime` is always present. Unknown/unavailable Lua tokens are warned and skipped; native channel tokens and service booleans are validated strictly. Changing boot selections requires restart.

Adding a module requires its app registrar, discovery/selection entry, build dependency, and Kconfig option where optional. Skills load documentation; they neither enable modules nor grant permissions.

Legacy configuration is preserved and pauses runtime startup. Use `tools/lua_migration/` to preflight offline DATA and the readonly configuration selection export; do not repair migration failures by deleting user state.

## Lua driver READMEs are for agents

`components/lua_modules/lua_driver_xxx/README.md` files are agent-facing operating instructions. Keep APIs, return values, errors, native resource limits, cancellation and cleanup accurate. Module discovery is authoritative for availability; bundled documentation alone is not.

## ESP-IDF directory removal

Rust `std::fs::remove_dir_all` and `DirEntry::metadata` can pull in `lstat`, which
ESP-IDF does not export. Use the `EspIdfFs` implementation in `claw-sys`; it uses
stat on the symlink-free FATFS/SD VFS and a bounded heap traversal. Keep all four
prebuilt archives synchronized and link a firmware application after changes.
