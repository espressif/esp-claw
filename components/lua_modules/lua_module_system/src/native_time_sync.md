# Native time synchronization

`claw_time_sync_create/start/request/stop/delete` own the SNTP worker and wake semaphore. The host serializes lifecycle calls and retains callback contexts until deletion. Configuration is copied. A process-wide reservation prevents two instances from taking ownership of ESP-IDF's singleton SNTP client.

An invalid clock triggers synchronization when the network is ready. Manual requests are asynchronous and coalesce; failed attempts retry with bounded waits. A valid clock is announced once at startup, and successful requests notify the host so it can refresh scheduled work. The service does not depend on Lua or the tool registry.

`stop(wait_ms)` wakes the worker and bounds the caller's wait. A timeout leaves the instance alive; wait again before deletion. SNTP waits check shutdown every 100 ms. Callbacks must return promptly. Only SDK clients successfully initialized by this service are deinitialized by it.

Host lifecycle and synchronization tests: `python3 components/lua_modules/lua_module_system/test_host/time_sync/run_tests.py`. These use an SDK test double and do not verify actual network synchronization.
