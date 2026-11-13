# Offline Lua migration

User workflow: [English](../../docs/src/content/docs/en/reference-project/lua-migration.mdx) / [中文](../../docs/src/content/docs/zh-cn/reference-project/lua-migration.mdx).

`migrate.py` never connects to a device or executes Lua. `validate.c` includes production parsers; function-section garbage collection excludes mutation and service code from the host validator. Host compilation needs the resolved edge_agent Lua/cJSON dependencies and a C compiler. `convert.py` contains the deliberately limited transformations; new conversion patterns need semantic fixtures, not text substitution.

Run tests from the repository root:

```sh
python3 -m unittest discover -s tools/lua_migration/tests -v
python3 application/edge_agent/components/app_config/test_host/run_tests.py
```

The tests cover native parser rejection, syntax errors, source/history preservation, pending-call warnings, visibility migration, independent output, stale/tampered bundles, symlinks, and recovery after an unjournaled rename. They do not simulate physical flash or SD power failure. Retain the NVS backup separately: old scheduler checkpoints are not automatically transferred, and all migrated schedules remain disabled until explicitly reviewed.
