local publish = require("event_publisher").publish

-- Malformed arguments may raise or return nil, detail; neither may admit an event.
local function rejects(envelope, label)
    local ok, receipt, err = pcall(publish, envelope)
    assert(not ok or (receipt == nil and type(err.code) == "string"), label)
end

rejects({ event_type = "sample" }, "missing source")
rejects({ source = "", event_type = "sample" }, "empty source")
rejects({ source = string.rep("s", 32), event_type = "sample" }, "source too long")
rejects({ source = "sensor", event_type = "sample", bogus = true }, "unknown field")
rejects({ source = "sensor", event_type = "sample", text = "\255" }, "invalid UTF-8")
rejects({ source = "sensor", event_type = "sample", message_id = "a\0b" }, "NUL in native field")
rejects({ source = "sensor", event_type = "sample", session_policy = "forever" }, "unknown session policy")
rejects({ source = "sensor", event_type = "sample", session_id = "4294967296" }, "session_id overflow")
rejects({ source = "sensor", event_type = "sample", payload = function() end }, "non-JSON payload")
rejects({ source = "sensor", event_type = "sample", text = string.rep("x", 64 * 1024 + 1) }, "envelope over 64 KiB")

local receipt = assert(publish({ source = "sensor", event_type = "sample", event_id = "explicit-id" }))
assert(receipt.status == "accepted" and receipt.event_id == "explicit-id")
return true
