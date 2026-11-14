# Native MCP script service

`claw_mcp_server` owns an MCP SDK engine, copied script exports, HTTP listener
and bounded client sessions. It borrows the application Lua runtime and mDNS
object. `create/register_script/start/stop/delete` are independent of Lua VM
lifetimes. Registrations may change only while stopped. Host shutdown order is:
stop accepting MCP requests, stop/join Lua jobs, delete the runtime and its
borrowed module contexts, delete the server, then delete mDNS.

`lua_module_mcp_server` contains Lua argument/result conversion. This service
does not depend on any Lua business module. `mcp_protocol` pins the SDK and
validates its JSON wire boundary; it contains no Lua code. The HTTP transport
keeps request body, session and callback context alive until the SDK returns.
The SDK's context-free callback is bridged with a scoped thread-local pointer;
MCP task augmentation is disabled so callbacks cannot escape to SDK workers.

HTTP handling is serial. The control mutex guards start/stop/registration;
it is never held while waiting for a script. The stop flag is atomic. The
handler polls job completion/disconnect every 50 ms. Cancelled jobs release
native resources at the next cooperative checkpoint; HTTP shutdown itself
does not forcibly delete Lua tasks. Session DELETE, expiry and server stop
cancel all jobs owned by that session. Session ids are host-generated and
cannot grant console/service privileges.

The existing unauthenticated LAN access policy is preserved. Browser origins
are rejected. This transport implements POST JSON request/response, initialized
notifications, bounded sessions and DELETE; it does not implement separate
GET subscriptions, OAuth or SDK task workers. See
`components/lua_modules/lua_module_mcp_server/README.md` for limits and Lua APIs.

Run `python3 components/lua_modules/lua_module_mcp_server/test_host/native/run_tests.py` for
real SDK/Lua/runtime ASan/UBSan tests with HTTP socket and mDNS platform doubles.
