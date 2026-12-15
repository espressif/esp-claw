# Lua Package Store

Browse the Skills Lab store, install, update or remove store Apps and skills, and publish local packages to a signed-in account through `local pkg = require("pkg")`. A native worker does the network and storage work in the background, so Lua calls return at once and the work continues after the calling job ends.

The built-in `skills_lab` Skill gives the Agent the same operations, and the App Store App is the on-device UI.

## API

| Function | Purpose |
| --- | --- |
| `pkg.refresh(query)` | Fetch one catalog page into local cache and return a job id. |
| `pkg.check(kind)` | Check latest store versions of installed packages and return a job id. |
| `pkg.install(kind, id, options?)` | Install or update a package and return a job id. |
| `pkg.remove(kind, id)` | Uninstall a writable package and return a job id. |
| `pkg.login()` | Start a store sign-in flow and return a job id. |
| `pkg.logout()` | Clear local sign-in token and return a job id. |
| `pkg.publish(kind, id, options?)` | Upload a writable package and return a job id. |
| `pkg.cancel(job_id)` | Request cancellation of a job. |
| `pkg.job(job_id)` | Return `{id, action, kind?, state, package?, version?, phase?, result?, done, total, error?}`. |
| `pkg.jobs()` | Return an array of remembered job tables, oldest first. |
| `pkg.wait(job_id, timeout_ms?)` | Wait until a job finishes and return its job table. |
| `pkg.catalog(query)` | Return cached page `{page, page_size, total, has_more, items}` or `nil, {code = "not_cached"}`. |
| `pkg.installed(kind)` | Return store-installed packages `{id, version, version_id, project_id, latest_version?, update}`. |
| `pkg.packages(kind)` | Return writable packages `{id, source}` (`"store"` or `"local"`). |
| `pkg.account()` | Return `{signed_in, account?, user_code?, verification_uri?}`. |
| `pkg.icon(url)` | Return cached icon path, or `nil, {code = "pending"}` while downloading. |
| `pkg.watch()` | Return a watcher (`take()`, `close()`) for `wait.any(...)`. |

## Conventions

- `kind` is `"app"` or `"skill"`; package ids are 1..63 characters of `[A-Za-z0-9_-]`. Invalid arguments raise Lua errors.
- Failing calls return `nil, {code, message}`. Codes: `unavailable` (the firmware has no package manager), `invalid_argument`, `busy` (the package already has an active job, all job slots are active, or the service is stopping), `not_found` (unknown job), `not_cached`, `pending`, `failed`, `timeout`.
- Network and install work runs as jobs. Each request returns a job id; read it with `pkg.job(id)`, wait for it with `pkg.wait(id)`, or follow every change with `pkg.watch()`.
- Only 8 jobs are remembered; a finished job is forgotten when its slot is reused.

## Jobs

### `pkg.refresh(query)`
- Fetches one catalog page into the local cache and returns a job id. `query = {kind, page?, q?, category?, lang?}`: `page` is 1-based (default 1), `q` searches text, `category` filters, `lang` (for example `"zh-cn"`) selects the description language.
- Also records the latest version of listed packages that are installed.

### `pkg.check(kind)`
- Looks up the latest version of every store-installed package of `kind` and returns a job id.

### `pkg.install(kind, id, options?)`
- Installs `id`, or updates it to the latest published version, and returns a job id.
- The download resumes across dropped connections, and the bundle is verified before any installed file changes. An update replaces the package atomically, and a reset during the replacement settles at the next boot.
- A package with local changes, or one not installed from the store, is replaced only with `{replace = true}`; otherwise the job fails with `local_changes`.
- A running App cannot be replaced; stop it first.

### `pkg.remove(kind, id)`
- Uninstalls a writable package and returns a job id. Firmware packages cannot be removed.

### `pkg.login()`
- Starts a sign-in and returns a job id. While the job runs in phase `"authorize"`, `pkg.account()` reports a `user_code` and a `verification_uri`; the user opens the page on a phone or computer and approves the code. Other jobs keep running meanwhile.
- The job finishes with `"logged_in"`, or fails with `denied` or `expired` (the code is valid for 10 minutes). Only one sign-in can be active; a successful one replaces the current account.
- The sign-in persists in the `skills_lab` settings (`src/settings/`) with the access token as a secret setting; the token is never written to files, logs or Lua.

### `pkg.logout()`
- Forgets the access token at once, revokes it when the store is reachable, and returns a job id that finishes with `"logged_out"`.

### `pkg.publish(kind, id, options?)`
- Uploads a writable package to the signed-in account, submits it for review and returns a job id. `options = {version?, notes?}`: `version` is a SemVer such as `"1.2.0"` or `"1.2.0-beta.1"`; without it the next patch version of the project is used, or `"1.0.0"` for the first upload. `notes` holds release notes of at most 2000 bytes.
- The store project is matched by package id and created on first use. The job table reports the chosen `version`.
- The job finishes with `"submitted"`, or with `"uploaded"` when another version of the project is still under review; the upload then stays a draft that can be submitted on the store website.
- Without a valid sign-in the job fails with `unauthorized`, and a token the store rejects is forgotten.

### `pkg.cancel(job_id)`
- Requests cancellation and returns `true`; it also returns `true` when the job has already finished. A cancelled install leaves the previous version in place.

### Job table
`pkg.job(job_id)`, `pkg.jobs()` (array, oldest first) and `pkg.wait()` return `{id, action, kind?, state, package?, version?, phase?, result?, done, total, error?}`:
- `action`: `"refresh"`, `"check"`, `"install"`, `"remove"`, `"login"`, `"logout"` or `"publish"`. `kind` is absent for sign-in jobs, `package` is set for install, remove and publish, and `version` for publish.
- `state`: `"queued"`, `"running"`, `"done"`, `"failed"` or `"cancelled"`.
- `phase` while running: `"fetch"`, `"check"`, `"resolve"`, `"download"`, `"verify"`, `"commit"` or `"remove"`; for sign-in `"request"`, `"authorize"`, `"account"` or `"revoke"`; for publish `"pack"`, `"prepare"`, `"upload"` or `"submit"`. `done`/`total` are bytes during `download` and `upload` (`total` is 0 when unknown) and packages during `check`.
- `result` when done: `"refreshed"`, `"checked"`, `"installed"`, `"updated"`, `"up_to_date"`, `"removed"`, `"logged_in"`, `"logged_out"`, `"submitted"` or `"uploaded"`.
- `error = {code, message}` when failed or cancelled. Codes: `network`, `server`, `not_found` (not published), `not_installed`, `builtin` (firmware package), `local_changes`, `too_large` (exceeds 64 files, 512 KiB per file or 2 MiB in total), `no_space`, `bad_bundle`, `rejected` (the device or the store refused the contents or the version), `busy` (in use, or changed during upload), `storage`, `no_memory`, `cancelled`, `unauthorized` (not signed in, or the sign-in expired), `denied` (the sign-in was declined), `expired` (the sign-in code expired), `quota` (too many unpublished versions on the account), `id_taken` (another author published this id).

### `pkg.wait(job_id, timeout_ms?)`
- Waits until the job finishes and returns its job table. Without `timeout_ms` it waits within the job deadline; when the time runs out it returns `nil, {code = "timeout"}` and the job keeps running.
- Raises the [job termination error](../../runtime/claw_lua_runtime/README.md#job-termination) when the calling job is cancelled.

## Local State

### `pkg.catalog(query)`
- Returns the cached page of a refreshed `query`, or `nil, {code = "not_cached"}`; refresh that same query first.
- Page: `{page, page_size, total, has_more, items}`. Each item has `id`, `version_id` and `state`, plus whichever of `project_id`, `version`, `name`, `description`, `category`, `tags`, `peripherals`, `featured`, `icon_url`, `size` (bundle bytes), `published_at` and `author` the store provides.
- `description` is in `query.lang` when the store has that translation. `state` is `"available"`, `"installed"`, `"update"` (a newer version exists), `"local"` (a package with this id exists but was not installed from the store or was changed), `"builtin"` (a firmware package owns the id) or `"too_large"`.

### `pkg.installed(kind)`
- Returns an array of store-installed packages: `{id, version, version_id, project_id, latest_version?, update}`. `latest_version` and `update` reflect the last refresh or check.

### `pkg.packages(kind)`
- Returns an array of every writable package of `kind` on the device: `{id, source}`, where `source` is `"store"` for packages installed from the store and `"local"` otherwise. Firmware packages are not listed.

### `pkg.account()`
- Returns `{signed_in, account?, user_code?, verification_uri?}`. `account` is the store handle; `user_code` and `verification_uri` are present while a sign-in waits for approval.

### `pkg.icon(url)`
- Returns the local path of a cached catalog icon. A missing icon is downloaded in the background and the call returns `nil, {code = "pending"}`; watchers fire when it is ready. `failed` means an earlier download failed, and `invalid_argument` means the URL is not a store icon.

## Watching

### `pkg.watch()`
- Returns a watcher that signals any job, catalog, icon or account change. Use it as a source in `require("wait").any(...)`.
- `watcher:take()` clears pending signals and returns `true` if any arrived. Re-read the state afterwards; signals coalesce.
- `watcher:close()` releases it; collection and `<close>` also release it.

## Example

```lua
local pkg = require("pkg")
local wait = require("wait")

local query = { kind = "app", lang = "zh-cn" }
local refreshed = assert(pkg.wait(assert(pkg.refresh(query)), 15000))
assert(refreshed.state == "done", refreshed.error and refreshed.error.message)
local page = assert(pkg.catalog(query))

local item = page.items[1]
if item and (item.state == "available" or item.state == "update") then
    local job = assert(pkg.install("app", item.id))
    local watch <close> = pkg.watch()
    local info = assert(pkg.job(job))
    while info.state == "queued" or info.state == "running" do
        wait.any({ watch }, 1000)
        watch:take()
        info = assert(pkg.job(job))
        print(info.phase, info.done, info.total)
    end
    assert(info.state == "done", info.error and info.error.message)
end
```
