# Native time synchronization

`claw_time_sync_create/start/request/get_status/stop/delete` own the SNTP worker and its semaphores. Start from `CLAW_TIME_SYNC_DEFAULT_CONFIG()`; the object copies the configuration and borrows callback contexts and server names until deletion. The host serializes lifecycle calls. A process-wide reservation prevents two instances from taking ownership of ESP-IDF's singleton SNTP client.

Each start synchronizes once the network is ready, even when the clock is already valid, because time retained across a reset may have drifted; an invalid clock always triggers synchronization. Manual requests are asynchronous and coalesce; each returns the number of the first attempt started after it, so a caller can wait until `get_status()` reports that many completed attempts; failed attempts retry after `sync_retry_ms`, and a successful synchronization repeats every `resync_interval_ms` (0 disables it). A valid clock is announced once at startup, and successful synchronizations notify the host so it can refresh scheduled work. `get_status()` reports the worker state, completed attempts, the last successful synchronization time and the last attempt result. The service does not depend on Lua or the tool registry.

`stop(wait_ms)` wakes the worker and waits for its exit signal. A timeout leaves the instance alive; wait again before deletion. SNTP waits check shutdown every 100 ms. Callbacks must return promptly. Only SDK clients successfully initialized by this service are deinitialized by it.

`claw_time_sync_service` wraps the core with the settings switch and the borrowed `claw_service_ref` used by Lua.

Host lifecycle and synchronization tests: `python3 components/lua_modules/lua_module_time/test_host/run_tests.py`. These use an SDK test double and do not verify actual network synchronization.
