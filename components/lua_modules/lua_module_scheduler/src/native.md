# Native scheduler

The host owns an opaque `claw_scheduler_handle_t` through `create/start/stop/delete`. Configuration and paths are copied; the event publisher and its context are borrowed. Each instance owns its entries, mutex, wake semaphore and worker. Hosts must assign distinct persistence paths to distinct instances.

All entry operations are synchronized. Event publication runs outside the state mutex, so the callback may inspect the service. Changes to a publishing entry, and reload while any entry is publishing, return `ESP_ERR_INVALID_STATE`. The callback must return promptly. Stop wakes the worker and has a caller-supplied deadline; a timeout leaves the object alive. Before deletion the host must also stop new external callers and wait for any API calls already in progress.

The scheduler emits owned-for-the-call event data and does not know about Lua VMs, Agents or IM backends. A successful publication records acceptance only. The application notifies `handle_time_sync` after a valid clock is established or corrected. Restart skips past ticks and retains pause/error states; failed publication is not automatically retried. Runtime state checkpoints are best effort after a committed definition or accepted event.

Definitions use bounded JSON files with a synchronized temporary file and recoverable `.bak` rename sequence. Runtime snapshots use the `scheduler` NVS namespace. At creation, an unusable definition file is moved to `<schedules>.corrupt` and the service starts empty, and an unreadable runtime snapshot is erased; `reload()` reports invalid definitions and keeps the current schedules. Parser nesting and token counts are bounded before cJSON allocation. Persistent millisecond fields use decimal strings; both exact JSON integers and strings are accepted when reading definitions.

Lua API and limits: [scheduler module](../README.md).

Run `python3 components/lua_modules/lua_module_scheduler/test_host/native/run_tests.py` for production service/persistence/real Lua tests under ASan/UBSan. FreeRTOS and NVS use host adapters; this does not verify device timing or flash power-loss behavior.
