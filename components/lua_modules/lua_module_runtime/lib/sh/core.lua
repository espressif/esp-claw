-- Shared helpers and the command registry of the sh library.
local M = {}

M.PIPE_MAX_BYTES = 262144
M.EDIT_MAX_BYTES = 262144
M.CHUNK_BYTES = 16384
M.WALK_MAX_DEPTH = 16
M.STATUS_FAILURE = 1
M.STATUS_USAGE = 2
M.WALK_MAX_ENTRIES = 4096
local EDIT_NEW_SUFFIX = ".edit-new"
local EDIT_OLD_SUFFIX = ".edit-old"

-- Commands raise ShError for expected failures; anything else is a bug or a job termination.
M.ShError = {}

function M.fail(format, ...)
    error(setmetatable({message = string.format(format, ...)}, M.ShError), 0)
end
local fail = M.fail

-- A command written in a way this subset cannot run (an unsupported feature, or an option with a missing or
-- invalid value) stops the whole command line like a syntax error, and the message ignores 2> redirections,
-- so a script that hides stderr cannot mistake it for empty output.
function M.abort(status, format, ...)
    error(setmetatable({message = string.format(format, ...), status = status}, M.ShError), 0)
end

function M.usage(format, ...)
    M.abort(M.STATUS_USAGE, format, ...)
end

function M.need(name, command)
    local ok, module = pcall(require, name)
    if not ok then
        fail("%s: needs the '%s' module, which is not available", command, name)
    end
    return module
end

M.commands, M.order = {}, {}

function M.command(name, usage, run)
    M.commands[name] = {usage = usage, run = run}
    M.order[#M.order + 1] = name
end

function M.normalize(path)
    local parts = {}
    for part in path:gmatch("[^/]+") do
        if part == ".." then
            parts[#parts] = nil
        elseif part ~= "." then
            parts[#parts + 1] = part
        end
    end
    return "/" .. table.concat(parts, "/")
end

function M.resolve(ctx, path)
    return M.normalize(path:sub(1, 1) == "/" and path or ctx.cwd .. "/" .. path)
end

function M.join(dir, name)
    return (dir == "/" and "" or dir) .. "/" .. name
end

function M.basename(path)
    return path:match("([^/]+)/*$") or path
end

function M.listdir(ctx, command, path)
    local ok, entries, err = pcall(ctx.storage.listdir, path)
    if not ok or not entries then
        fail("%s: %s: %s", command, path, tostring(not ok and entries or err))
    end
    table.sort(entries, function(a, b) return a.name < b.name end)
    return entries
end

function M.human(bytes)
    local value, units, unit = tonumber(bytes) or 0, "BKMGT", 1
    while value >= 1024 and unit < #units do
        value, unit = value / 1024, unit + 1
    end
    return string.format(unit == 1 and "%.0f%s" or value < 10 and "%.1f%s" or "%.0f%s", value, units:sub(unit, unit))
end

function M.to_integer(command, option, value, min, max)
    local number = math.tointeger(tonumber(value))
    if not number or number < (min or 0) or (max and number > max) then
        M.usage("%s: invalid value '%s' for %s", command, tostring(value), option)
    end
    return number
end

-- Parse grouped short options anywhere before `--`; `values` lists options that take an argument and
-- `lists` those among them that may repeat, collected into arrays.
function M.parse(command, args, flags, values, lists)
    local options, operands, i = {}, {}, 1
    while i <= #args do
        local arg = args[i]
        if arg == "--" then
            table.move(args, i + 1, #args, #operands + 1, operands)
            break
        elseif arg:sub(1, 1) == "-" and #arg > 1 then
            local k = 2
            while k <= #arg do
                local c = arg:sub(k, k)
                if values and values:find(c, 1, true) then
                    local value = arg:sub(k + 1)
                    if value == "" then
                        i = i + 1
                        value = args[i] or M.usage("%s: option -%s requires a value", command, c)
                    end
                    if lists and lists:find(c, 1, true) then
                        options[c] = options[c] or {}
                        table.insert(options[c], value)
                    else
                        options[c] = value
                    end
                    break
                elseif c ~= "-" and flags and flags:find(c, 1, true) then
                    options[c], k = true, k + 1
                else
                    M.usage("%s: unsupported option %s (see '%s --help')", command, c == "-" and arg or "-" .. c, command)
                end
            end
        else
            operands[#operands + 1] = arg
        end
        i = i + 1
    end
    return options, operands
end

function M.open_file(command, path, mode)
    mode = mode or "rb"
    local file, err = io.open(path, mode)
    if file and mode == "rb" then
        -- Directories may open but fail on read; probe so errors stay command failures.
        local _, read_err = file:read(0)
        if read_err then
            file:close()
            file, err = nil, path .. ": " .. read_err
        end
    end
    return file or fail("%s: %s", command, err)
end

-- Read in chunks because read(n) reserves n bytes up front; nil means the file exceeds limit.
function M.read_file(command, path, limit)
    local file <close> = M.open_file(command, path)
    local parts, size = {}, 0
    for chunk in file:lines(M.CHUNK_BYTES) do
        size = size + #chunk
        if size > limit then
            return nil
        end
        parts[#parts + 1] = chunk
    end
    return table.concat(parts)
end

-- Install data as the new contents of target. FAT rename does not replace, so keep the original as a
-- backup until the new file is in place; a stale temp is overwritten.
function M.replace_file(ctx, command, target, data)
    local temp, backup = target .. EDIT_NEW_SUFFIX, target .. EDIT_OLD_SUFFIX
    if ctx.storage.stat(backup) then
        fail("%s: remove the leftover %s first", command, backup)
    end
    local file <close> = M.open_file(command, temp, "wb")
    local written, err = file:write(data)
    local closed, close_err = file:close()
    local ok = written and closed
    err = err or close_err
    if ok then
        ok, err = os.rename(target, backup)
    end
    if ok then
        ok, err = os.rename(temp, target)
        if not ok and not os.rename(backup, target) then
            fail("%s: installing %s failed (%s); original kept at %s", command, target, tostring(err), backup)
        end
    end
    local leftover = ok and backup or temp
    local removed, remove_err = os.remove(leftover)
    if not ok then
        fail("%s: writing %s: %s", command, target, tostring(err))
    elseif not removed then
        fail("%s: %s updated but %s remains: %s", command, target, leftover, tostring(remove_err))
    end
end

-- Input sources: named files, or the pipeline input when no file (or "-") is given.
function M.sources(ctx, command, operands, input)
    local list = {}
    for _, operand in ipairs(#operands > 0 and operands or {"-"}) do
        if operand ~= "-" then
            list[#list + 1] = {label = operand, path = M.resolve(ctx, operand)}
        elseif input then
            list[#list + 1] = {label = "-", text = input}
        else
            fail("%s: no input; pass a file or pipe into it", command)
        end
    end
    return list
end

-- Iterate lines without their newline; a for loop closes the file when it exits early.
function M.lines(command, source)
    if source.text then
        return source.text == "" and function() end or source.text:gmatch("([^\n]*)\n?"), nil, nil, nil
    end
    local file = M.open_file(command, source.path)
    return file:lines("l"), nil, nil, file
end

function M.banner(out, list, index)
    if #list > 1 then
        out:write((index > 1 and "\n" or "") .. "==> " .. list[index].label .. " <==\n")
    end
end

function M.glob_pattern(glob)
    local escaped = glob:gsub("[%^%$%(%)%%%.%[%]%+%-]", "%%%0")
    return "^" .. escaped:gsub("%*", ".*"):gsub("%?", ".") .. "$"
end

function M.walk(ctx, command, root, max_depth, visit)
    local visited = 0
    local function descend(path, depth)
        for _, entry in ipairs(M.listdir(ctx, command, path)) do
            visited = visited + 1
            if visited > M.WALK_MAX_ENTRIES then
                fail("%s: more than %d entries under %s; narrow the path", command, M.WALK_MAX_ENTRIES, root)
            end
            local child = M.join(path, entry.name)
            visit(child, entry)
            if entry.type == "dir" and depth + 1 < max_depth then
                descend(child, depth + 1)
            end
        end
    end
    descend(root, 0)
end

return M
