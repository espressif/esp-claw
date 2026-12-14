---
{
  "name": "skills_lab",
  "description": "Find, install, update or uninstall Apps and Skills from the ESP-Claw Skills Lab store on this device, list what is installed from it, sign the device in to a Skills Lab account, or publish an App or Skill made on this device to the store."
}
---

# Skills Lab Store

Every action is one `lua_exec` call of `{CUR_SKILL_DIR}/scripts/skills_lab.lua` with `args.action`. The native package manager downloads, verifies and installs in the background, so the device stays usable and a job keeps running if the script returns early. Report an error's `error` code and `message` directly; do not retry with changed arguments unless the user asks. `unavailable` means this firmware has no package manager.

## Search

```json
{"path":"{CUR_SKILL_DIR}/scripts/skills_lab.lua","args":{"action":"search","q":"weather","lang":"zh-cn"}}
```

- Optional args: `kind` (`"app"` or `"skill"`; omit for both), `q` (keywords, prefer English), `category`, `page` (1-based), `lang` (`"zh-cn"` when talking to the user in Chinese).
- The result has an `app` and/or `skill` section with `items`, `total` and `has_more`. Present the best matches with name, kind, exact `id`, version and a short description. App and Skill ids can overlap; never guess a kind or derive an id from a name.
- `state` tells what installing would do: `available` installs, `update` updates, `installed` is current, `local` means a package with this id exists on the device but was not installed from the store or was changed, `builtin` is part of the firmware and cannot be changed, `too_large` exceeds the device limits (64 files, 512 KiB per file, 2 MiB in total).

## Install or update

1. Know the exact `kind` and `id` and the item's `peripherals` from a search. Compare them with `board_hardware_info`; if a required peripheral is missing, stop unless the user explicitly wants it installed anyway.
2. Install (the same call updates an installed package to the latest version):

```json
{"path":"{CUR_SKILL_DIR}/scripts/skills_lab.lua","args":{"action":"install","kind":"app","id":"weather_clock"}}
```

3. Read the returned job:
   - `state: "done"` with `result` `installed`, `updated` or `up_to_date` is success. An App appears in the Launcher; it is not started. A Skill is available to you immediately.
   - `state: "queued"` or `"running"` means the download is still going (`phase`, `progress` in percent). Call `{"action":"wait","job":<job>}` to keep waiting; do not start the install again.
   - `local_changes`: the package on the device is not the store copy. Ask the user, then repeat with `"replace": true`, which discards the local version.
   - `busy`: the App is running or another job owns this package. Ask the user to close the App, or wait for the other job.
   - `network` or `server`: check the device's Wi-Fi or try later. `no_space`: storage is full.

Use `{"action":"cancel","job":<job>}` when the user wants to stop a download; the previous version stays installed.

## Installed packages and updates

```json
{"path":"{CUR_SKILL_DIR}/scripts/skills_lab.lua","args":{"action":"installed","check":true}}
```

Lists store-installed packages per kind (`id`, `version`, `latest_version`, `update`). `check: true` first asks the store for the latest versions; a failed check is reported as `check_error` next to the cached list. Firmware packages and packages copied by other means are not listed. Update a package with the install action.

## Uninstall

Confirm with the user first, then:

```json
{"path":"{CUR_SKILL_DIR}/scripts/skills_lab.lua","args":{"action":"remove","kind":"skill","id":"weather"}}
```

`result: "removed"` is success. Any App or Skill in writable storage can be removed, including `local` ones; `builtin` packages are part of the firmware and cannot be removed, and `not_installed` means nothing with this id is in writable storage. A running App returns `busy`.

## Account

Publishing needs a Skills Lab account. Check the state, which also lists the Apps and Skills in writable storage that can be published (`id`, `source` `"store"` or `"local"`):

```json
{"path":"{CUR_SKILL_DIR}/scripts/skills_lab.lua","args":{"action":"account"}}
```

To sign in, start the login and tell the user the returned `user_code` and `verification_uri`: they open the address on a phone or computer, sign in and approve that code. The App Store shows the same code on its "Me" tab.

```json
{"path":"{CUR_SKILL_DIR}/scripts/skills_lab.lua","args":{"action":"login"}}
```

Then call `{"action":"wait","job":<job>}` until it finishes: `result: "logged_in"` is success, error `denied` means the user rejected the code and `expired` means it timed out; start a new login only if the user asks. `{"action":"cancel","job":<job>}` abandons a pending login. `{"action":"logout"}` signs the device out (`result: "logged_out"`).

## Publish

Publish only when the user asks, with the exact `kind` and `id` from the account action. Packages with `source: "store"` belong to their store author; publishing them fails unless the user is that author.

```json
{"path":"{CUR_SKILL_DIR}/scripts/skills_lab.lua","args":{"action":"publish","kind":"app","id":"my_timer","notes":"First release"}}
```

- Optional args: `version` (`MAJOR.MINOR.PATCH`; by default the first release is 1.0.0 and later ones bump the patch), `notes` (release notes, up to 2000 characters).
- Read the job like an install. `result: "submitted"` means the `version` is waiting for review; `uploaded` means it was saved as a draft because another version of the project is still under review.
- `unauthorized`: sign in again. `too_large`: the package exceeds the store limits. `rejected`: the store refused the package; report the `message`. `quota`: the account has too many unpublished versions. `id_taken`: another author already owns this id; choose a new id only if the user agrees.
