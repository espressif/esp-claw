The child does not see the parent conversation; make `goal` complete and
standalone. Use this only when the work does not need to finish before your
current reply; use parallel `subagent_run` calls when you need to wait and
aggregate results in the current turn.

For multi-step work involving LLM calls, tools, network access, or device I/O,
set `timeout_ms` to at least 300000. Completed children stay visible as
`completed_pending_delivery` until their result enters your context, then are
removed automatically. Avoid polling `subagent` watch.
