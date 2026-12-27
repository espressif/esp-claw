-- Network commands of the sh library.
local core = require("sh.core")
local command, fail, need, parse = core.command, core.fail, core.need, core.parse

local PING_MAX_COUNT = 20
local PING_MAX_SIZE = 1400
local PING_DEFAULT_SIZE = 56
local PING_MAX_SECONDS = 10
local PROBE_MAX_SECONDS = 30
local PORT_MAX = 65535
local REQUEST_BODY_MAX_BYTES = 262144
local BUFFERED_MAX_SECONDS = 120
local DOWNLOAD_MAX_SECONDS = 2147483
local FORM_CONTENT_TYPE = "application/x-www-form-urlencoded"
local DEFAULT_FILENAME = "index.html"
local HTTP_OK_MIN, HTTP_OK_MAX, HTTP_ERROR_MIN = 200, 299, 400

local CURL_LONG = {
    silent = "s", ["show-error"] = "S", fail = "f", location = "L", include = "i", head = "I", ["remote-name"] = "O",
    output = "o", request = "X", header = "H", data = "d", ["data-raw"] = "d", ["max-time"] = "m",
}
local WGET_LONG = {quiet = "q", ["output-document"] = "O", timeout = "T"}

-- Rewrite long options to their short forms; `--name=value` becomes the option and its value.
local function short_options(args, map)
    local result = {}
    for _, arg in ipairs(args) do
        local name, value = arg:match("^%-%-([%w-]+)=(.*)$")
        local short = map[name or arg:match("^%-%-([%w-]+)$")]
        if short then
            result[#result + 1] = "-" .. short
            result[#result + 1] = value
        else
            result[#result + 1] = arg
        end
    end
    return result
end

local function milliseconds(command_name, option, value, min_seconds, max_seconds)
    local seconds = tonumber(value)
    if not seconds or seconds < min_seconds or seconds > max_seconds then
        fail("%s: %s must be %s-%s seconds", command_name, option, min_seconds, max_seconds)
    end
    return math.floor(seconds * 1000 + 0.5)
end

command("ping", "ping [-c 1-20] [-i SECONDS] [-W SECONDS] [-s SIZE] HOST", function(_, args, _, out)
    local options, operands = parse("ping", args, nil, "ciWs")
    if #operands ~= 1 then
        fail("ping: expected one host")
    end
    local host = operands[1]
    local size = options.s and core.to_integer("ping", "-s", options.s, 0, PING_MAX_SIZE)
    local result, err = need("net", "ping").ping(host, {
        count = options.c and core.to_integer("ping", "-c", options.c, 1, PING_MAX_COUNT),
        interval_ms = options.i and milliseconds("ping", "-i", options.i, 0.1, PING_MAX_SECONDS),
        timeout_ms = options.W and milliseconds("ping", "-W", options.W, 0.1, PING_MAX_SECONDS),
        size = size,
    })
    if not result then
        fail("ping: %s", err and err.message or "failed")
    end
    out:line(string.format("PING %s (%s): %d data bytes", host, result.address, size or PING_DEFAULT_SIZE))
    for _, reply in ipairs(result.replies) do
        out:line(reply.replied and string.format("%d bytes from %s: icmp_seq=%d%s time=%d ms", reply.bytes, result.address,
            reply.seq, reply.ttl and " ttl=" .. reply.ttl or "", reply.time_ms) or "Request timeout for icmp_seq=" .. reply.seq)
    end
    out:line(string.format("--- %s ping statistics ---\n%d packets transmitted, %d received, %.0f%% packet loss, time %d ms", host,
        result.transmitted, result.received, result.loss_percent, result.time_ms))
    if result.min_ms then
        out:line(string.format("rtt min/avg/max = %d/%.1f/%d ms", result.min_ms, result.avg_ms, result.max_ms))
    end
end)

command("dns", "dns NAME...", function(_, args, _, out)
    local _, operands = parse("dns", args)
    if #operands == 0 then
        fail("dns: missing host name")
    end
    local net = need("net", "dns")
    for _, name in ipairs(operands) do
        local addresses, err = net.resolve(name)
        for _, address in ipairs(addresses or fail("dns: %s", err and err.message or "failed")) do
            out:line(name .. " has address " .. address)
        end
    end
end)

command("ifinfo", "ifinfo [KEY]", function(_, args, _, out)
    local _, operands = parse("ifinfo", args)
    for _, item in ipairs(need("net", "ifinfo").ifinfo()) do
        if not operands[1] or operands[1] == item.key then
            out:line(string.format("%s%s: %s%s", item.key, item.desc and " (" .. item.desc .. ")" or "", item.up and "up" or "down",
                item.default and ", default" or ""))
            if item.mac then
                out:line("  mac " .. item.mac .. (item.hostname and "  hostname " .. item.hostname or ""))
            end
            if item.ip then
                out:line(string.format("  inet %s  netmask %s  gateway %s", item.ip, item.netmask, item.gateway))
            end
            for _, address in ipairs(item.ipv6 or {}) do
                out:line("  inet6 " .. address)
            end
            if #item.dns > 0 then
                out:line("  dns " .. table.concat(item.dns, " "))
            end
        end
    end
end)

command("nc", "nc -z [-v] [-w SECONDS] HOST PORT...: TCP connect probe; prints each result, "
    .. "fails if any port is closed", function(_, args, _, out)
    local options, operands = parse("nc", args, "zv", "w")
    if not options.z then
        fail("nc: only port probes with -z are supported")
    elseif #operands < 2 then
        fail("nc: expected HOST PORT...")
    end
    local net = need("net", "nc")
    local host, timeout_ms = operands[1], options.w and milliseconds("nc", "-w", options.w, 0.1, PROBE_MAX_SECONDS)
    local status = 0
    for i = 2, #operands do
        local port = core.to_integer("nc", "port", operands[i], 1, PORT_MAX)
        local result, err = net.tcp_probe(host, port, {timeout_ms = timeout_ms})
        if result then
            out:line(string.format("Connection to %s (%s) %d port [tcp] succeeded in %d ms", host, result.address, port, result.time_ms))
        else
            status = core.STATUS_FAILURE
            out:line(string.format("nc: connect to %s port %d (tcp) failed: %s", host, port, err and err.message or "failed"))
        end
    end
    return status
end)

local function url_filename(url)
    local path = (url:gsub("[?#].*$", "")):match("^%a[%w+.-]*://[^/]*(/.*)$") or ""
    return path:match("([^/]+)$") or DEFAULT_FILENAME
end

-- Argument errors raise inside http.request; report them as command failures.
local function fetch(command_name, request)
    local ok, response, err = pcall(need("http", command_name).request, request)
    if not ok then
        fail("%s: %s", command_name, tostring(response))
    end
    return response or fail("%s: %s", command_name, err and err.message or "request failed")
end

local function write_body(command_name, out, body)
    if not utf8.len(body) then
        fail("%s: the response is binary (%d bytes); save it to a file instead", command_name, #body)
    end
    out:write(body)
end

local function set_output(ctx, request, path)
    if path and path ~= "-" then
        request.output_path = core.resolve(ctx, path)
    else
        request.max_bytes = core.PIPE_MAX_BYTES
    end
end

local function timeout(command_name, option, value, request)
    return value and milliseconds(command_name, option, value, 0.001, request.output_path and DOWNLOAD_MAX_SECONDS or BUFFERED_MAX_SECONDS)
end

local function curl_headers(list, has_body)
    local headers, typed = {}, false
    for _, header in ipairs(list or {}) do
        local name, value = header:match("^%s*([^:%s]+)%s*:%s*(.-)%s*$")
        if not name then
            fail("curl: invalid header '%s'; use 'Name: value'", header)
        end
        headers[name], typed = value, typed or name:lower() == "content-type"
    end
    if has_body and not typed then
        headers["Content-Type"] = FORM_CONTENT_TYPE
    end
    return next(headers) and headers or nil
end

command("curl", "curl [-sSfLiIO] [-o FILE] [-X METHOD] [-H 'NAME: VALUE']... [-d DATA|@FILE] [-m SECONDS] URL: "
    .. "redirects are always followed, -f fails on HTTP errors", function(ctx, args, _, out)
    local options, operands = parse("curl", short_options(args, CURL_LONG), "sSfLiIO", "oXHdm", "H")
    if #operands ~= 1 then
        fail("curl: expected one URL")
    end
    local url, body = operands[1], options.d
    if body and body:sub(1, 1) == "@" then
        body = core.read_file("curl", core.resolve(ctx, body:sub(2)), REQUEST_BODY_MAX_BYTES) or
            fail("curl: %s exceeds %d bytes", body:sub(2), REQUEST_BODY_MAX_BYTES)
    end
    local request = {
        url = url, body = body, headers = curl_headers(options.H, body ~= nil),
        method = options.X and options.X:upper() or options.I and "HEAD" or body and "POST" or "GET",
    }
    set_output(ctx, request, options.o or options.O and url_filename(url))
    request.timeout_ms = timeout("curl", "-m", options.m, request)
    local response = fetch("curl", request)
    if options.f and response.status >= HTTP_ERROR_MIN then
        if response.output_path then
            os.remove(response.output_path)
        end
        fail("curl: (22) The requested URL returned error: %d", response.status)
    end
    if options.i or options.I then
        out:line("HTTP " .. response.status)
        for _, header in ipairs(response.headers) do
            out:line(header.name .. ": " .. header.value)
        end
        out:line("")
    end
    if response.body then
        write_body("curl", out, response.body)
    end
end)

command("wget", "wget [-q] [-O FILE] [-T SECONDS] URL: saves to the URL's file name unless -O; "
    .. "-O - prints the body", function(ctx, args, _, out)
    local options, operands = parse("wget", short_options(args, WGET_LONG), "q", "OT")
    if #operands ~= 1 then
        fail("wget: expected one URL")
    end
    local request = {url = operands[1]}
    set_output(ctx, request, options.O or url_filename(operands[1]))
    request.timeout_ms = timeout("wget", "-T", options.T, request)
    local response = fetch("wget", request)
    if response.status < HTTP_OK_MIN or response.status > HTTP_OK_MAX then
        if response.output_path then
            os.remove(response.output_path)
        end
        fail("wget: server returned HTTP %d", response.status)
    end
    if response.body then
        write_body("wget", out, response.body)
    elseif not options.q then
        out:line(string.format("saved '%s' [%d bytes]", options.O or url_filename(operands[1]), response.bytes))
    end
end)
