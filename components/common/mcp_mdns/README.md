# MCP discovery owner

The application creates one `mcp_mdns_handle_t` and lends it to the client and
server. Configuration strings are copied and immutable. The object owns the
SDK mDNS singleton reservation, lazy initialization, advertisement and mutex.
Only the owner frees the SDK; a failed initialization leaves no owned SDK state.
Delete after all borrowers have stopped.

Queries return caller-owned cJSON, bound discovery to 20 remote entries and
at most 10 seconds, and serialize against advertisement changes. Busy queries
fail instead of waiting behind another operation. Output allocation failures
release the complete partial tree. Invalid/oversized discovered identities fail
explicitly; URLs preserve IPv6 bracket syntax and are not silently truncated.
