-- System and control commands of the sh library.
local core = require("sh.core")
local command, fail, need, parse = core.command, core.fail, core.need, core.parse

local SLEEP_MAX_SECONDS = 86400
local TASKS_WINDOW_MAX_MS = 60000
local REBOOT_DEFAULT_SECONDS = 0.5
local REBOOT_MAX_SECONDS = 86400
local REBOOT_REASON = "sh reboot"

command("date", "date [+FORMAT]: os.date format plus %s", function(_, args, _, out)
    local _, operands = parse("date", args)
    local format = operands[1] or "+%Y-%m-%d %H:%M:%S %Z"
    if format:sub(1, 1) ~= "+" then
        fail("date: the format must start with '+'")
    end
    local ok, text = pcall(os.date, (format:sub(2):gsub("%%(.)", {s = os.time()})))
    out:line(ok and (text:gsub("%s+$", "")) or fail("date: %s", tostring(text)))
end)

command("uptime", "uptime", function(_, args, _, out)
    parse("uptime", args)
    local seconds = need("system", "uptime").info().uptime_s
    local days = seconds // 86400
    out:line(string.format("up %s%02d:%02d:%02d", days > 0 and days .. (days == 1 and " day, " or " days, ") or "",
        seconds % 86400 // 3600, seconds % 3600 // 60, seconds % 60))
end)

command("free", "free [-h]: internal and PSRAM heap", function(_, args, _, out)
    local options = parse("free", args, "h")
    local memory = need("system", "free").memory()
    local function size(value)
        return options.h and core.human(value) or tostring(value)
    end
    out:line(string.format("%-9s %10s %10s %10s %10s %10s", "", "total", "used", "free", "min_free", "largest"))
    for _, name in ipairs({"internal", "psram"}) do
        local pool = memory[name]
        if pool then
            out:line(string.format("%-9s %10s %10s %10s %10s %10s", name, size(pool.total), size(pool.total - pool.free),
                size(pool.free), size(pool.min_free), size(pool.largest_block)))
        end
    end
end)

local function tasks(name)
    return function(_, args, _, out)
        local options = parse(name, args, nil, "sni")
        local sort = options.s or "cpu"
        if not ("|cpu|stack|name|prio|"):find("|" .. sort .. "|", 1, true) then
            fail("%s: -s supports cpu, stack, name or prio", name)
        end
        local limit = options.n and core.to_integer(name, "-n", options.n, 1) or math.huge
        local system = need("system", name)
        local list
        if system.cpu then
            local cpu, err = system.cpu({window_ms = options.i and core.to_integer(name, "-i", options.i, 1, TASKS_WINDOW_MAX_MS)})
            list = cpu and cpu.tasks or fail("%s: %s", name, err and err.message or "unavailable")
        elseif options.i then
            fail("%s: -i needs FreeRTOS run time statistics", name)
        elseif system.tasks then
            list = system.tasks()
        else
            fail("%s: needs the FreeRTOS trace facility", name)
        end
        for _, task in ipairs(list) do
            task.cpu = task.cpu_percent or -1
        end
        local keys = {cpu = "cpu", stack = "stack_free_bytes", prio = "priority"}
        table.sort(list, function(a, b)
            local key = keys[sort]
            if key and a[key] ~= b[key] then
                return (a[key] < b[key]) == (sort == "stack")
            end
            return a.name < b.name
        end)
        out:line(string.format("%-16s %-9s %4s %4s %6s %8s", "NAME", "STATE", "PRIO", "CORE", "CPU%", "STACK"))
        for index, task in ipairs(list) do
            if index > limit then
                break
            end
            out:line(string.format("%-16s %-9s %4d %4s %6s %8d", task.name, task.state, task.priority, tostring(task.core or "-"),
                task.cpu >= 0 and string.format("%.1f", task.cpu) or "-", task.stack_free_bytes))
        end
    end
end

command("tasks", "tasks [-s cpu|stack|name|prio] [-n N] [-i MS]: CPU % of one core over MS (default 500)", tasks("tasks"))
command("ps", "ps [-s cpu|stack|name|prio] [-n N] [-i MS]: same as tasks", tasks("ps"))
command("top", "top [-s cpu|stack|name|prio] [-n N] [-i MS]: same as tasks, one snapshot", tasks("top"))

command("uname", "uname [-asrvm]: -s application, -r firmware version, -v ESP-IDF version, "
    .. "-m chip and revision", function(_, args, _, out)
    local options = parse("uname", args, "asrvm")
    local info = need("system", "uname").info()
    local fields = {
        {"s", info.firmware.app_name}, {"r", info.firmware.version}, {"v", info.firmware.idf},
        {"m", info.chip.model .. " rev " .. tostring(info.chip.revision)},
    }
    local picked = {}
    for _, field in ipairs(fields) do
        if options.a or options[field[1]] then
            picked[#picked + 1] = field[2]
        end
    end
    out:line(#picked > 0 and table.concat(picked, " ") or info.firmware.app_name)
end)

command("reboot", "reboot [-d SECONDS]: restart the device after SECONDS (default 0.5)", function(_, args, _, out)
    local options = parse("reboot", args, nil, "d")
    local seconds = tonumber(options.d or REBOOT_DEFAULT_SECONDS)
    if not seconds or seconds < 0 or seconds > REBOOT_MAX_SECONDS then
        core.usage("reboot: invalid delay '%s'", tostring(options.d))
    end
    local system = need("system", "reboot")
    if not system.restart then
        fail("reboot: this firmware does not support restarts")
    end
    local delay_ms = math.floor(seconds * 1000 + 0.5)
    local ok, err = system.restart({delay_ms = delay_ms, reason = REBOOT_REASON})
    if not ok then
        fail("reboot: %s", err and err.message or "failed")
    end
    out:line(string.format("restart scheduled in %d ms", delay_ms))
end)

command("sleep", "sleep SECONDS: fractions allowed", function(_, args)
    local _, operands = parse("sleep", args)
    local seconds = tonumber(operands[1])
    if #operands ~= 1 or not seconds or seconds < 0 or seconds > SLEEP_MAX_SECONDS then
        fail("sleep: invalid time interval '%s'", tostring(operands[1]))
    end
    need("time", "sleep").sleep_ms(math.floor(seconds * 1000 + 0.5))
end)

command("true", "true: exit status 0", function() end)

command("false", "false: exit status 1", function()
    return 1
end)

local TEST_KINDS = {["-e"] = "any", ["-f"] = "file", ["-d"] = "dir", ["-s"] = "size"}

local function test(ctx, args)
    local negate = args[1] == "!"
    if negate then
        table.remove(args, 1)
    end
    local result
    if #args <= 1 then
        result = (args[1] or "") ~= ""
    elseif #args == 2 and (args[1] == "-n" or args[1] == "-z") then
        result = (args[2] ~= "") == (args[1] == "-n")
    elseif #args == 2 and TEST_KINDS[args[1]] then
        local kind, entry = TEST_KINDS[args[1]], ctx.storage.stat(core.resolve(ctx, args[2]))
        result = entry ~= nil and (kind == "any" or entry.type == kind or
            (kind == "size" and entry.type == "file" and (tonumber(entry.size) or 1) > 0))
    elseif #args == 3 and (args[2] == "=" or args[2] == "!=") then
        result = (args[1] == args[3]) == (args[2] == "=")
    else
        core.usage("test: unsupported expression '%s'", table.concat(args, " "))
    end
    return result ~= negate and 0 or 1
end

command("test", "test [!] -e|-f|-d|-s PATH | -n|-z TEXT | A = B | A != B", function(ctx, args)
    return test(ctx, args)
end)

command("[", "[ EXPRESSION ]: same as test", function(ctx, args)
    if args[#args] ~= "]" then
        fail("[: missing ']'")
    end
    return test(ctx, table.move(args, 1, #args - 1, 1, {}))
end)
