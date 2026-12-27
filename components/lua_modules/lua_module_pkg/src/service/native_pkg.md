# Native package manager

`claw_pkg` downloads, installs, updates and removes store packages for any number of package kinds (today Apps and skills). It owns one worker task, a fixed table of `CLAW_PKG_MAX_JOBS` job slots, an icon download queue and the receipts of store-installed packages. Callers only queue work and read snapshots; nothing they call touches the network or rewrites installed packages.

## Lifecycle

`claw_pkg_create()` copies the configuration, loads the receipts, settles an interrupted commit from the journal, wipes stale staging trees and starts the worker. It touches only the filesystem and the installer `recover()`/`installed_revision()` callbacks, so a host can create it before the App registry or Agent exist. `claw_pkg_get_ref()` returns the `claw_service_ref` bound to the Lua module.

`claw_pkg_stop()` rejects new jobs, cancels queued and running ones, joins the worker, notifies listeners and then quiesces the reference like other services. Lua watchers borrow the reference only while registering and stay registered without a lease; `claw_pkg_delete()` refuses while a listener remains, a lease is active or the worker runs. The host cancels Lua work first, stops the package manager before the services its installers call (Agent, App service) and deletes it after the Lua runtime.

## Backends

Each kind is served by a `claw_pkg_installer_t` that owns the installed tree:

- `limits` and `path_filter` are enforced by the bundle extractor before any file is written.
- `presence()` is a cheap probe (absent, present, or a read-only firmware package) and may run on any task.
- `installed_revision()` and `staged_revision()` hash a tree; the same hash of a pristine install equals the receipt revision, which is how local edits are detected.
- `commit()` moves a complete staged tree into place, failing with `ESP_ERR_INVALID_STATE` when the installed revision no longer matches `expected_revision`; `remove()` deletes a writable package. Both report `ESP_ERR_NOT_FINISHED` while the package is in use.
- `recover()` settles a commit interrupted by a reset.

The transport is a `claw_pkg_transport_t` with one `get(url, offset, sink)` call. `claw_pkg_http` implements it on `esp_http_client` with one keep-alive connection, the certificate bundle, Range requests and redirects; host tests inject a fake one.

## Jobs

- Refresh fetches `GET /api/v1/projects` for one query and stores a compact page under `cache_dir/catalog/`. Check fetches `GET /api/v1/packages/{kind}/{id}` for every receipt. Both update the receipts' latest-version hints.
- Install resolves the release, checks local changes, device limits and free space, then streams the bundle straight into `cache_dir/staging/<job>` through the extractor, verifying size, per-file CRC and SHA-256. Interrupted downloads resume with Range requests; a server that ignores Range is handled by skipping the received prefix. The commit writes `data_dir/journal.json`, calls `commit()`, then saves the receipt and clears the journal. The staging tree is always removed.
- Remove refuses firmware packages, calls `remove()` and drops the receipt.
- Retryable HTTP statuses (429 and 5xx) and network errors back off exponentially; cancellation is checked between chunks and during back-off.

`cache_dir` is discardable (catalog pages and icons are bounded LRU caches); `data_dir` holds `installed.json` and the journal, both written atomically.

## Listeners

`claw_pkg_add_listener()` callbacks run on the worker or a caller task after any job, catalog or icon change. They must not block or call back into the package manager. The Lua module turns them into coalesced wait-source events.
