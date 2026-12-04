local mqtt = require("mqtt")
local uri = assert(args.uri)

local function rejects(options, what)
    local ok, client = pcall(mqtt.client, options)
    assert(not ok or client == nil, what)
end

rejects({}, "uri is required")
rejects({ uri = uri, protocol = "5.0" }, "only MQTT 3.1.1 is accepted")
rejects({ uri = uri, session = { keep_alive = 5 } }, "keep_alive below 10 s")
rejects({ uri = uri, reconnect = { interval_ms = 50 } }, "reconnect interval below 100 ms")
rejects({ uri = uri, will = { payload = "bye" } }, "will needs a topic")
rejects({ uri = uri, tls = { client_cert = "cert" } }, "client_cert needs client_key")
rejects({ uri = uri, tls = { ca = "pem", ca_file = "/ca.pem" } }, "inline and file CA are exclusive")
rejects({ uri = uri, limits = { event_queue = 2 } }, "event_queue below 4")

-- Nothing listens on the URI, so the connection attempt must surface as an error event.
local client = assert(mqtt.client({ uri = uri, client_id = "claw-test", reconnect = { enabled = false } }))
local seen = {}
client:on("before_connect", function() seen.before_connect = true end)
client:on("error", function(event) seen.error = event end)
client:on("disconnected", function(event) seen.disconnected = event end)
assert(client:start())
for _ = 1, args.polls do
    client:process_events(args.poll_ms)
    if seen.error and seen.disconnected then
        break
    end
end
assert(seen.before_connect, "before_connect must precede the attempt")
assert(seen.error and math.type(seen.error.error_type) == "integer" and seen.error.error_type ~= 0, "refused connection must report an error")
assert(seen.disconnected, "an aborted attempt reports disconnected")
assert(client:state() ~= "connected")

assert(not pcall(client.process_events, client, -1), "negative timeout raises")
assert(not pcall(client.process_events, client, 0, 65), "max_events above 64 raises")
assert(client:stats().callback_errors == 0)
assert(client:stop())
assert(client:close())
assert(client:close())
return true
