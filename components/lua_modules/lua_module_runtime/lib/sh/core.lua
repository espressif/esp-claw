-- Shared helpers and the command registry of the sh library.
local M = {}

M.PIPE_MAX_BYTES = 262144
M.EDIT_MAX_BYTES = 262144
M.CHUNK_BYTES = 16384
M.WALK_MAX_DEPTH = 16
M.STATUS_FAILURE = 1
local WALK_MAX_ENTRIES = 4096
local EDIT_NEW_SUFFIX = ".edit-new"
local EDIT_OLD_SUFFIX = ".edit-old"

-- Commands raise ShError for expected failures; anything else is a bug or a job termination.
M.ShError = {}

function M.fail(format, ...)
    error(setmetatable({message = string.format(format, ...)}, M.ShError), 0)
end
local fail = M.fail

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
    local ok, entries = pcall(ctx.storage.listdir, path)
    if not ok then
        fail("%s: %s: %s", command, path, tostring(entries))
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
        fail("%s: invalid value '%s' for %s", command, tostring(value), option)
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
                        value = args[i] or fail("%s: option -%s requires a value", command, c)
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
                    fail("%s: unsupported option %s (see '%s --help')", command, c == "-" and arg or "-" .. c, command)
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
            if visited > WALK_MAX_ENTRIES then
                fail("%s: more than %d entries under %s; narrow the path", command, WALK_MAX_ENTRIES, root)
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

-- Index just past the end of the set that opens at index i, following Lua's rules: `^` may follow `[`,
-- the first member may be `]`, and `%` escapes the next character. The second result is false when
-- the set has no closing `]`.
local function set_end(pattern, i)
    local k = i + 1
    if pattern:sub(k, k) == "^" then
        k = k + 1
    end
    repeat
        if pattern:sub(k, k) == "" then
            return #pattern + 1, false
        end
        k = k + (pattern:sub(k, k) == "%" and 2 or 1)
    until pattern:sub(k, k) == "]"
    return k + 1, true
end

-- Split a pattern at its top-level `|`, giving each extended-syntax alternative as a Lua pattern.
function M.alternatives(command, pattern)
    local list, start, i, depth = {}, 1, 1, 0
    while i <= #pattern do
        local c = pattern:sub(i, i)
        if c == "[" then
            i = set_end(pattern, i) - 1
        elseif c == "%" then
            i = i + 1
        elseif c == "(" or c == ")" then
            depth = depth + (c == "(" and 1 or -1)
        elseif c == "|" then
            if depth > 0 then
                fail("%s: alternation inside ( ) is not supported; give each alternative separately with -e", command)
            end
            list[#list + 1], start = pattern:sub(start, i - 1), i + 1
        end
        i = i + 1
    end
    list[#list + 1] = pattern:sub(start)
    return list
end

local PATTERN_HINT = "patterns are Lua patterns: %d %a %w %s classes, %. for a literal dot, ( ) captures; -F matches literal text"

-- Reject regex syntax that Lua patterns would silently read as something else, then check validity.
-- Lua parses a pattern lazily while matching, so structural errors are found here rather than on the
-- first line that reaches them.
function M.check_pattern(command, pattern)
    local i, depth = 1, 0
    while i <= #pattern do
        local c = pattern:sub(i, i)
        if c == "\\" then
            fail("%s: '%s' is regex syntax; %s", command, pattern:sub(i, i + 1), PATTERN_HINT)
        elseif c == "%" then
            local class = pattern:sub(i + 1, i + 1)
            if class == "" then
                fail("%s: pattern ends with '%%'; write %%%% for a literal percent sign", command)
            elseif class == "b" then
                if #pattern < i + 3 then
                    fail("%s: %%b needs two characters, as in %%b()", command)
                end
                i = i + 2
            elseif class == "f" and pattern:sub(i + 2, i + 2) ~= "[" then
                fail("%s: %%f needs a set, as in %%f[%%w]", command)
            end
            i = i + 1
        elseif c == "[" then
            if pattern:sub(i, i + 1) == "[[" and pattern:sub(i + 2, i + 2) == ":" then
                fail("%s: POSIX classes such as [[:space:]] are regex syntax; %s", command, PATTERN_HINT)
            end
            local stop, closed = set_end(pattern, i)
            if not closed then
                fail("%s: '[' has no closing ']'; write %%[ for a literal bracket or use -F", command)
            end
            i = stop - 1
        elseif c == "{" and pattern:find("^%d", i + 1) then
            fail("%s: {n,m} repetition is regex syntax; repeat the item or use + and *", command)
        elseif c == "(" then
            depth = depth + 1
        elseif c == ")" then
            if depth == 0 then
                fail("%s: ')' has no matching '('; write %%) for a literal parenthesis or use -F", command)
            elseif pattern:find("^[*+?]", i + 1) then
                fail("%s: quantifiers after ( ) are regex syntax; Lua applies them to single items only", command)
            end
            depth = depth - 1
        end
        i = i + 1
    end
    if depth > 0 then
        fail("%s: '(' has no matching ')'; write %%( for a literal parenthesis or use -F", command)
    end
    local ok, err = pcall(string.find, "", pattern)
    if not ok then
        fail("%s: invalid pattern: %s; %s", command, tostring(err), PATTERN_HINT)
    end
end

-- Lower-case a Lua pattern except class letters after `%`, matching against lower-cased lines.
function M.lower_pattern(pattern)
    return (pattern:gsub("(%%?)(.)", function(escape, c) return escape .. (escape == "" and c:lower() or c) end))
end

return M
