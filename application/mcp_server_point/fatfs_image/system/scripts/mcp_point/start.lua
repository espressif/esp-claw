local thread = require("thread")
local json = require("json")
local storage = require("storage")
local path = assert(args.path, "path is required")
if path:sub(1, 1) ~= "/" then path = storage.join_path(storage.get_root_dir(), "scripts", path) end
local input = args.args and args.args ~= "" and json.decode(args.args) or json.object({})
local timeout = args.timeout_ms and args.timeout_ms ~= "" and assert(tonumber(args.timeout_ms), "timeout_ms is invalid") or nil
return thread.start(path, input, {timeout_ms=timeout, name=args.name, exclusive=args.exclusive, replace=args.replace == "true"})
