# Runtime Lua module

`local runtime = require("runtime")` exposes execution identity and discovery.

- `runtime.context()` returns a fresh table with source, job_id, principal,
  session_id, agent_id, turn_id, request_id and any channel/chat_id/correlation_id/tool_call_id
  supplied by the host. File jobs also include `script_path`, the absolute path
  of this VM's script; inline code omits it. Numeric identifiers are decimal strings. Changing this
  table does not change authority, resource limits or routing identity.
- `runtime.modules()` returns an array of the registered native modules and Lua
  libraries in the configured require directories. Each entry has name, kind
  (`native` or `lua`), optional source path, and documentation when bundled docs
  are available. Native registrations and earlier directories take precedence.
  Discovery is bounded to 256 entries and 8 directory levels; it does not execute
  the modules. A listing is a current filesystem view, not a dependency snapshot.

Read the returned documentation paths with `storage.read_file`. Libraries can
change between discovery and loading. Module loading still applies the runtime's
script size and VM allocation limits. This module does not disclose credentials.
