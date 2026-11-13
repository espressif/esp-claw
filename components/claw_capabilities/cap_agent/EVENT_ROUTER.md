# Temporary Agent RPC adapter

This directory only retains the strict `{method,args}` bridge needed by the old
router rules during the Lua module migration. It borrows the application-owned
Agent service and accepts system/console callers. It owns no streams or tasks.

The permanent interfaces are documented in
[Agent service](../../claw_modules/claw_agent_service/README.md) and
[Lua agent module](../../lua_modules/lua_module_agent/README.md).
IM ingress and the web session catalog now call native service methods directly.
`/session` parsing belongs to `claw_im_session`; event-to-router translation lives
in `app_claw/app_agent_service.c` and synchronously maintains IM pending state.

The adapter and this directory will be removed when router actions are switched
to system Lua scripts. Do not add new RPC methods or callers.
