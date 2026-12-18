The child does not see the parent conversation; make `goal` complete and
standalone. Multiple `subagent_run` calls emitted in the same turn execute in
parallel and return all results together—prefer this over `subagent_spawn` when
you need the results before replying.

For multi-step work involving LLM calls, tools, network access, or device I/O,
set `timeout_ms` to at least 300000.
