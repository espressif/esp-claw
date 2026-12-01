-- Restricted shell-style commands over the standard io/os libraries and device modules.
local M = {}

-- Output keeps 1/N of the job's inline result limit as JSON escaping headroom, so it stays inline.
local INLINE_HEADROOM_DIVISOR = 8
local PIPE_MAX_BYTES = 262144
local EDIT_MAX_BYTES = 262144
local EDIT_NEW_SUFFIX = ".edit-new"
local EDIT_OLD_SUFFIX = ".edit-old"
local CHUNK_BYTES = 16384
local WALK_MAX_DEPTH = 16
local WALK_MAX_ENTRIES = 4096
local DEFAULT_LINES = 10
local HEX_ROW_BYTES = 16
local SLEEP_MAX_SECONDS = 86400
local STATUS_FAILURE = 1
local STATUS_USAGE = 2
local STATUS_NOT_FOUND = 127
local DEV_NULL = "/dev/null"

local ShError = {}
local Full = {}

local function fail(format, ...)
    error(setmetatable({message = string.format(format, ...)}, ShError), 0)
end

local function need(name, command)
    local ok, module = pcall(require, name)
    if not ok then
        fail("%s: needs the '%s' module, which is not available", command, name)
    end
    return module
end

-- Output buffer that keeps the prefix within its limit. Final outputs drop the rest so every command
-- still finishes with its own status; strict pipe buffers raise Full, since losing data there fails the command.
local Sink = {}
Sink.__index = Sink

function Sink:write(text)
    self.total = self.total + #text
    if self.truncated then
        return
    end
    local room = self.limit - self.size
    if #text > room then
        if self.strict then
            error(Full, 0)
        end
        -- Cut on a UTF-8 character boundary; results must stay valid text.
        while room > 0 and (text:byte(room + 1) & 0xC0) == 0x80 do
            room = room - 1
        end
        self.parts[#self.parts + 1] = text:sub(1, room)
        self.size, self.truncated = self.size + room, true
        return
    end
    self.parts[#self.parts + 1] = text
    self.size = self.size + #text
end

function Sink:line(text)
    self:write(text .. "\n")
end

function Sink:text()
    return table.concat(self.parts)
end

local function sink(limit, strict)
    return setmetatable({parts = {}, size = 0, total = 0, limit = limit, strict = strict}, Sink)
end

-- Redirection target; a write error fails the command.
local FileSink = {line = Sink.line}
FileSink.__index = FileSink

function FileSink:write(text)
    local ok, err = self.file:write(text)
    if not ok then
        fail("sh: %s: %s", self.path, tostring(err))
    end
end

local NullSink = {write = function() end, line = function() end}

local function normalize(path)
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

local function resolve(ctx, path)
    return normalize(path:sub(1, 1) == "/" and path or ctx.cwd .. "/" .. path)
end

local function join(dir, name)
    return (dir == "/" and "" or dir) .. "/" .. name
end

local function basename(path)
    return path:match("([^/]+)/*$") or path
end

local function listdir(ctx, command, path)
    local ok, entries = pcall(ctx.storage.listdir, path)
    if not ok then
        fail("%s: %s: %s", command, path, tostring(entries))
    end
    table.sort(entries, function(a, b) return a.name < b.name end)
    return entries
end

local function human(bytes)
    local value, units, unit = tonumber(bytes) or 0, "BKMGT", 1
    while value >= 1024 and unit < #units do
        value, unit = value / 1024, unit + 1
    end
    return string.format(unit == 1 and "%.0f%s" or value < 10 and "%.1f%s" or "%.0f%s", value, units:sub(unit, unit))
end

local function to_integer(command, option, value, min, max)
    local number = math.tointeger(tonumber(value))
    if not number or number < (min or 0) or (max and number > max) then
        fail("%s: invalid value '%s' for %s", command, tostring(value), option)
    end
    return number
end

-- Parse grouped short options anywhere before `--`; `values` lists options that take an argument.
local function parse(command, args, flags, values)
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
                    options[c] = value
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

-- Rewrite the `-N` line-count shorthand of head and tail to `-n N`.
local function count_shorthand(args)
    local result = {}
    for _, arg in ipairs(args) do
        if arg:match("^%-%d+$") then
            result[#result + 1] = "-n"
        end
        result[#result + 1] = arg:match("^%-(%d+)$") or arg
    end
    return result
end

local function open_file(command, path, mode)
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
local function read_file(command, path, limit)
    local file <close> = open_file(command, path)
    local parts, size = {}, 0
    for chunk in file:lines(CHUNK_BYTES) do
        size = size + #chunk
        if size > limit then
            return nil
        end
        parts[#parts + 1] = chunk
    end
    return table.concat(parts)
end

-- Input sources: named files, or the pipeline input when no file (or "-") is given.
local function sources(ctx, command, operands, input)
    local list = {}
    for _, operand in ipairs(#operands > 0 and operands or {"-"}) do
        if operand ~= "-" then
            list[#list + 1] = {label = operand, path = resolve(ctx, operand)}
        elseif input then
            list[#list + 1] = {label = "-", text = input}
        else
            fail("%s: no input; pass a file or pipe into it", command)
        end
    end
    return list
end

-- Iterate lines without their newline; a for loop closes the file when it exits early.
local function lines(command, source)
    if source.text then
        return source.text == "" and function() end or source.text:gmatch("([^\n]*)\n?"), nil, nil, nil
    end
    local file = open_file(command, source.path)
    return file:lines("l"), nil, nil, file
end

local function banner(out, list, index)
    if #list > 1 then
        out:write((index > 1 and "\n" or "") .. "==> " .. list[index].label .. " <==\n")
    end
end

local function glob_pattern(glob)
    local escaped = glob:gsub("[%^%$%(%)%%%.%[%]%+%-]", "%%%0")
    return "^" .. escaped:gsub("%*", ".*"):gsub("%?", ".") .. "$"
end

local function walk(ctx, command, root, max_depth, visit)
    local visited = 0
    local function descend(path, depth)
        for _, entry in ipairs(listdir(ctx, command, path)) do
            visited = visited + 1
            if visited > WALK_MAX_ENTRIES then
                fail("%s: more than %d entries under %s; narrow the path", command, WALK_MAX_ENTRIES, root)
            end
            local child = join(path, entry.name)
            visit(child, entry)
            if entry.type == "dir" and depth + 1 < max_depth then
                descend(child, depth + 1)
            end
        end
    end
    descend(root, 0)
end

local commands, order = {}, {}

local function command(name, usage, run)
    commands[name] = {usage = usage, run = run}
    order[#order + 1] = name
end

command("pwd", "pwd: print the base of relative paths", function(ctx, args, _, out)
    parse("pwd", args)
    out:line(ctx.cwd)
end)

local function ls_line(entry, name, options)
    local suffix = entry.type == "dir" and "/" or ""
    if not options.l then
        return name .. suffix
    end
    local size = entry.type == "dir" and "-" or options.h and human(entry.size) or tostring(entry.size or 0)
    local mtime = type(entry.mtime) == "number" and os.date("%Y-%m-%d %H:%M", entry.mtime) or "-"
    local kind = entry.type == "dir" and "d" or entry.type == "file" and "-" or "?"
    return string.format("%s %10s %s %s%s", kind, size, mtime, name, suffix)
end

command("ls", "ls [-alh] [PATH...]: -l long, -a dot files, -h human sizes", function(ctx, args, _, out)
    local options, operands = parse("ls", args, "alh")
    operands = #operands > 0 and operands or {ctx.cwd}
    for index, operand in ipairs(operands) do
        local path = resolve(ctx, operand)
        local entry, detail = ctx.storage.stat(path)
        if not entry then
            fail("ls: cannot access '%s': %s", operand, detail and detail.message or "not found")
        elseif entry.type ~= "dir" then
            out:line(ls_line(entry, operand, options))
        else
            if #operands > 1 then
                out:write((index > 1 and "\n" or "") .. operand .. ":\n")
            end
            for _, child in ipairs(listdir(ctx, "ls", path)) do
                if options.a or child.name:sub(1, 1) ~= "." then
                    out:line(ls_line(child, child.name, options))
                end
            end
        end
    end
end)

command("cat", "cat [-n] [FILE...]: -n numbers lines", function(ctx, args, input, out)
    local options, operands = parse("cat", args, "n")
    local number = 0
    for _, source in ipairs(sources(ctx, "cat", operands, input)) do
        if options.n then
            for line in lines("cat", source) do
                number = number + 1
                out:write(string.format("%6d\t%s\n", number, line))
            end
        elseif source.text then
            out:write(source.text)
        else
            local file <close> = open_file("cat", source.path)
            for chunk in file:lines(CHUNK_BYTES) do
                out:write(chunk)
            end
        end
    end
end)

command("head", "head [-n N | -N] [-c BYTES] [FILE...]", function(ctx, args, input, out)
    local options, operands = parse("head", count_shorthand(args), nil, "nc")
    local list = sources(ctx, "head", operands, input)
    local count = to_integer("head", options.c and "-c" or "-n", options.c or options.n or DEFAULT_LINES)
    for index, source in ipairs(list) do
        banner(out, list, index)
        if options.c then
            local file <close> = source.path and open_file("head", source.path)
            out:write(file and (file:read(count) or "") or source.text:sub(1, count))
        else
            local remaining = count
            for line in lines("head", source) do
                if remaining == 0 then
                    break
                end
                remaining = remaining - 1
                out:line(line)
            end
        end
    end
end)

command("tail", "tail [-n N | -n +K | -N] [-c +K] [FILE...]: +K starts at line or byte K", function(ctx, args, input, out)
    local options, operands = parse("tail", count_shorthand(args), nil, "nc")
    local list = sources(ctx, "tail", operands, input)
    if options.c then
        local start = to_integer("tail", "-c", options.c:match("^%+(%d+)$") or fail("tail: -c takes +K, got '%s'", options.c), 1)
        for index, source in ipairs(list) do
            banner(out, list, index)
            if source.text then
                out:write(source.text:sub(start))
            else
                local file <close> = open_file("tail", source.path)
                file:seek("set", start - 1)
                for chunk in file:lines(CHUNK_BYTES) do
                    out:write(chunk)
                end
            end
        end
        return
    end
    local count = tostring(options.n or DEFAULT_LINES)
    local from = count:sub(1, 1) == "+" and to_integer("tail", "-n", count:sub(2), 1)
    local keep = not from and to_integer("tail", "-n", count)
    for index, source in ipairs(list) do
        banner(out, list, index)
        local ring, total = {}, 0
        for line in lines("tail", source) do
            total = total + 1
            if from and total >= from then
                out:line(line)
            elseif keep and keep > 0 then
                ring[(total - 1) % keep + 1] = line
            end
        end
        for n = math.max(total - (keep or 0) + 1, 1), keep and total or 0 do
            out:line(ring[(n - 1) % keep + 1])
        end
    end
end)

command("wc", "wc [-lwc] [FILE...]", function(ctx, args, input, out)
    local options, operands = parse("wc", args, "lwc")
    local all = not (options.l or options.w or options.c)
    local list, totals = sources(ctx, "wc", operands, input), {0, 0, 0}
    local function emit(counts, label)
        local fields = {}
        for i, flag in ipairs({"l", "w", "c"}) do
            if all or options[flag] then
                fields[#fields + 1] = string.format("%7d", counts[i])
            end
        end
        out:line(table.concat(fields, " ") .. (label ~= "-" and " " .. label or ""))
    end
    for _, source in ipairs(list) do
        local counts = {0, 0, 0}
        local function count(text)
            counts[1] = counts[1] + select(2, text:gsub("\n", ""))
            counts[2] = counts[2] + select(2, text:gsub("%S+", ""))
            counts[3] = counts[3] + #text
        end
        if source.text then
            count(source.text)
        else
            local file <close> = open_file("wc", source.path)
            for line in file:lines("L") do
                count(line)
            end
        end
        for i = 1, 3 do
            totals[i] = totals[i] + counts[i]
        end
        emit(counts, source.label)
    end
    if #list > 1 then
        emit(totals, "total")
    end
end)

local function mkdir(ctx, path)
    local ok, err = pcall(ctx.storage.mkdir, path)
    if not ok then
        fail("mkdir: cannot create '%s': %s", path, tostring(err))
    end
end

command("mkdir", "mkdir [-p] DIR...: -p creates parents", function(ctx, args)
    local options, operands = parse("mkdir", args, "p")
    if #operands == 0 then
        fail("mkdir: missing operand")
    end
    for _, operand in ipairs(operands) do
        local path = resolve(ctx, operand)
        local entry = ctx.storage.stat(path)
        if entry then
            if not options.p or entry.type ~= "dir" then
                fail("mkdir: cannot create '%s': File exists", operand)
            end
        else
            if not options.p then
                -- storage.mkdir creates parents; plain mkdir keeps the POSIX missing-parent error.
                local parent = path:match("^(.*)/[^/]*$")
                parent = ctx.storage.stat(parent == "" and "/" or parent)
                if not parent or parent.type ~= "dir" then
                    fail("mkdir: cannot create '%s': No such file or directory", operand)
                end
            end
            mkdir(ctx, path)
        end
    end
end)

command("rm", "rm [-rf] PATH...: -r directories, -f ignore missing", function(ctx, args)
    local options, operands = parse("rm", args, "rf")
    if #operands == 0 then
        fail("rm: missing operand")
    end
    for _, operand in ipairs(operands) do
        local path = resolve(ctx, operand)
        local entry = ctx.storage.stat(path)
        local ok, err = true, nil
        if not entry then
            ok, err = options.f, "No such file or directory"
        elseif entry.type ~= "dir" then
            ok, err = os.remove(path)
        elseif not options.r then
            ok, err = false, "Is a directory (use -r)"
        else
            ok, err = ctx.storage.remove_tree(path)
            err = err and err.message
        end
        if not ok then
            fail("rm: cannot remove '%s': %s", operand, tostring(err))
        end
    end
end)

-- Copy or move targets: DEST itself, or DEST/basename(SOURCE) when DEST is a directory.
local function targets(ctx, command, operands)
    if #operands < 2 then
        fail("%s: missing destination operand", command)
    end
    local dest = resolve(ctx, operands[#operands])
    local dest_entry = ctx.storage.stat(dest)
    local into = dest_entry and dest_entry.type == "dir"
    if #operands > 2 and not into then
        fail("%s: target '%s' is not a directory", command, operands[#operands])
    end
    local list = {}
    for i = 1, #operands - 1 do
        local source = resolve(ctx, operands[i])
        local entry = ctx.storage.stat(source) or fail("%s: cannot stat '%s': No such file or directory", command, operands[i])
        local target = into and join(dest, basename(source)) or dest
        -- FATFS paths are case-insensitive, so a case-only difference still names the source.
        if target:lower() == source:lower() then
            fail("%s: '%s' and '%s' are the same file", command, operands[i], operands[#operands])
        end
        list[#list + 1] = {source = source, target = target, entry = entry, label = operands[i]}
    end
    return list
end

command("cp", "cp SOURCE... DEST: files only", function(ctx, args)
    local _, operands = parse("cp", args)
    for _, item in ipairs(targets(ctx, "cp", operands)) do
        if item.entry.type == "dir" then
            fail("cp: '%s' is a directory (no -r)", item.label)
        end
        local input <close> = open_file("cp", item.source)
        local output <close> = open_file("cp", item.target, "wb")
        local ok, err = true, nil
        for chunk in input:lines(CHUNK_BYTES) do
            ok, err = output:write(chunk)
            if not ok then
                break
            end
        end
        if ok then
            ok, err = output:close()
        end
        if not ok then
            fail("cp: writing '%s': %s", item.target, tostring(err))
        end
    end
end)

command("mv", "mv SOURCE... DEST: keeps an existing destination", function(ctx, args)
    local _, operands = parse("mv", args)
    for _, item in ipairs(targets(ctx, "mv", operands)) do
        if ctx.storage.stat(item.target) then
            fail("mv: '%s' exists; remove it first", item.target)
        end
        local ok, err = os.rename(item.source, item.target)
        if not ok then
            fail("mv: cannot move '%s': %s", item.label, err)
        end
    end
end)

command("df", "df [-h]: DATA storage", function(ctx, args, _, out)
    local options = parse("df", args, "h")
    local space = ctx.storage.get_free_space()
    local function size(value)
        return options.h and human(value) or tostring(value)
    end
    local total = tonumber(space.total) or 0
    out:line(string.format("%-10s %10s %10s %10s %5s %s", "Filesystem", "Size", "Used", "Avail", "Use%", "Mounted on"))
    out:line(string.format("%-10s %10s %10s %10s %4.0f%% %s", "data", size(space.total), size(space.used), size(space.free),
        total > 0 and (tonumber(space.used) or 0) * 100 / total or 0, ctx.storage.get_root_dir()))
end)

-- Lower-case a Lua pattern except class letters after `%`, matching against lower-cased lines.
local function lower_pattern(pattern)
    return (pattern:gsub("(%%?)(.)", function(escape, c) return escape .. (escape == "" and c:lower() or c) end))
end

command("grep", "grep [-ivnclFr] [-m N] [-e PATTERN | PATTERN] [FILE...]: Lua patterns, -F literal, -r directories", function(ctx, args, input, out)
    local options, operands = parse("grep", args, "ivnclFr", "me")
    local pattern = options.e or table.remove(operands, 1) or fail("grep: missing pattern")
    local plain = options.F == true
    if options.i then
        pattern = plain and pattern:lower() or lower_pattern(pattern)
    end
    local ok, err = pcall(string.find, "", pattern, 1, plain)
    if not ok then
        fail("grep: invalid pattern: %s", tostring(err))
    end
    local max_count = options.m and to_integer("grep", "-m", options.m, 1)
    local list = {}
    if not options.r then
        list = sources(ctx, "grep", operands, input)
    end
    for _, operand in ipairs(options.r and (#operands > 0 and operands or {ctx.cwd}) or {}) do
        local path = resolve(ctx, operand)
        local entry = ctx.storage.stat(path) or fail("grep: %s: No such file or directory", operand)
        if entry.type ~= "dir" then
            list[#list + 1] = {label = operand, path = path}
        else
            walk(ctx, "grep", path, WALK_MAX_DEPTH, function(child, item)
                if item.type == "file" then
                    list[#list + 1] = {label = child, path = child}
                end
            end)
        end
    end
    local prefix, selected = #list > 1 or options.r, false
    for _, source in ipairs(list) do
        local matches, number = 0, 0
        for line in lines("grep", source) do
            number = number + 1
            if ((options.i and line:lower() or line):find(pattern, 1, plain) ~= nil) ~= (options.v == true) then
                matches = matches + 1
                if options.l then
                    break
                elseif line:find("\0", 1, true) and not options.c then
                    out:line("Binary file " .. source.label .. " matches")
                    break
                elseif not options.c then
                    out:line((prefix and source.label .. ":" or "") .. (options.n and number .. ":" or "") .. line)
                end
                if max_count and matches >= max_count then
                    break
                end
            end
        end
        if options.l and matches > 0 then
            out:line(source.label)
        elseif options.c then
            out:line((prefix and source.label .. ":" or "") .. matches)
        end
        selected = selected or matches > 0
    end
    return selected and 0 or 1
end)

command("find", "find [PATH...] [-name GLOB] [-iname GLOB] [-type f|d] [-maxdepth N]", function(ctx, args, _, out)
    local roots, tests, max_depth, i = {}, {}, WALK_MAX_DEPTH, 1
    while i <= #args and args[i]:sub(1, 1) ~= "-" do
        roots[#roots + 1], i = args[i], i + 1
    end
    while i <= #args do
        local test, value = args[i], args[i + 1] or fail("find: missing argument to '%s'", args[i])
        if test == "-name" or test == "-iname" then
            tests[test] = glob_pattern(test == "-iname" and value:lower() or value)
        elseif test == "-type" and (value == "f" or value == "d") then
            tests.type = value == "f" and "file" or "dir"
        elseif test == "-maxdepth" then
            max_depth = to_integer("find", "-maxdepth", value, 0, WALK_MAX_DEPTH)
        else
            fail("find: unsupported '%s %s' (see 'find --help')", test, value)
        end
        i = i + 2
    end
    local function visit(path, entry)
        local name = basename(path)
        if (not tests.type or entry.type == tests.type) and (not tests["-name"] or name:find(tests["-name"]))
            and (not tests["-iname"] or name:lower():find(tests["-iname"])) then
            out:line(path)
        end
    end
    for _, root in ipairs(#roots > 0 and roots or {"."}) do
        local path = resolve(ctx, root)
        local entry = ctx.storage.stat(path) or fail("find: '%s': No such file or directory", root)
        visit(path, entry)
        if entry.type == "dir" and max_depth > 0 then
            walk(ctx, "find", path, max_depth, visit)
        end
    end
end)

local function split(line, separator)
    local fields = {}
    if separator then
        for field in (line .. separator):gmatch("(.-)" .. separator:gsub("%p", "%%%0")) do
            fields[#fields + 1] = field
        end
    else
        for field in line:gmatch("%S+") do
            fields[#fields + 1] = field
        end
    end
    return fields
end

command("sort", "sort [-rnu] [-k N[,M]] [-t SEP] [FILE...]", function(ctx, args, input, out)
    local options, operands = parse("sort", args, "rnu", "kt")
    if options.t and #options.t ~= 1 then
        fail("sort: -t takes one character")
    end
    local first, last = (options.k or "1"):match("^(%d+),?(%d*)$")
    first, last = tonumber(first), tonumber(last)
    if not first or first < 1 then
        fail("sort: invalid key '%s'", options.k)
    end
    local rows, bytes = {}, 0
    for _, source in ipairs(sources(ctx, "sort", operands, input)) do
        for line in lines("sort", source) do
            bytes = bytes + #line + 1
            if bytes > PIPE_MAX_BYTES then
                fail("sort: input exceeds %d bytes", PIPE_MAX_BYTES)
            end
            local key = line
            if options.k then
                local fields = split(line, options.t)
                key = table.concat(fields, options.t or " ", first, math.min(last or #fields, #fields))
            end
            if options.n then
                key = tonumber(key:match("^%s*([+-]?%d*%.?%d+)")) or 0
            end
            rows[#rows + 1] = {line = line, key = key, index = #rows + 1}
        end
    end
    table.sort(rows, function(a, b)
        if a.key == b.key then
            return a.index < b.index
        end
        return (a.key < b.key) ~= (options.r == true)
    end)
    for i, row in ipairs(rows) do
        if not options.u or i == 1 or row.key ~= rows[i - 1].key then
            out:line(row.line)
        end
    end
end)

command("uniq", "uniq [-cd] [FILE]: -c counts, -d repeated only", function(ctx, args, input, out)
    local options, operands = parse("uniq", args, "cd")
    local previous, count = nil, 0
    local function flush()
        if previous ~= nil and not (options.d and count < 2) then
            out:line(options.c and string.format("%7d %s", count, previous) or previous)
        end
    end
    for _, source in ipairs(sources(ctx, "uniq", operands, input)) do
        for line in lines("uniq", source) do
            if line == previous then
                count = count + 1
            else
                flush()
                previous, count = line, 1
            end
        end
    end
    flush()
end)

local function parse_ranges(list)
    local ranges = {}
    for item in list:gmatch("[^,]+") do
        local first, dash, last = item:match("^(%d*)(%-?)(%d*)$")
        first = dash and (tonumber(first) or (dash == "-" and 1))
        last = first and (dash == "" and first or tonumber(last) or math.huge)
        if not first or first < 1 or last < first then
            fail("cut: invalid range '%s'", item)
        end
        ranges[#ranges + 1] = {first, last}
    end
    return ranges
end

command("cut", "cut -f LIST [-d SEP] | -c LIST [FILE...]: LIST like 1,3-5", function(ctx, args, input, out)
    local options, operands = parse("cut", args, nil, "fdc")
    local delimiter = options.d or "\t"
    if (options.f == nil) == (options.c == nil) or #delimiter ~= 1 then
        fail("cut: use one of -f or -c, and a one-character delimiter")
    end
    local ranges = parse_ranges(options.f or options.c)
    local function selected(index)
        for _, range in ipairs(ranges) do
            if index >= range[1] and index <= range[2] then
                return true
            end
        end
    end
    for _, source in ipairs(sources(ctx, "cut", operands, input)) do
        for line in lines("cut", source) do
            local picked, parts = {}, nil
            if options.c then
                parts = {}
                for i = 1, #line do
                    parts[i] = line:sub(i, i)
                end
            elseif line:find(delimiter, 1, true) then
                parts = split(line, delimiter)
            end
            for i, part in ipairs(parts or {}) do
                if selected(i) then
                    picked[#picked + 1] = part
                end
            end
            out:line(parts and table.concat(picked, options.f and delimiter or "") or line)
        end
    end
end)

command("sed", "sed -n 'Np' | 'A,Bp' | 'A,$p' [FILE...]", function(ctx, args, input, out)
    local options, operands = parse("sed", args, "n")
    local script = table.remove(operands, 1) or ""
    local first, comma, last = script:match("^(%d+)(,?)(%$?%d*)p$")
    first = first and tonumber(first)
    last = first and (last == "$" and math.huge or tonumber(last) or (comma == "" and first))
    if not options.n or not first or not last or last < first then
        fail("sed: only -n 'Np', 'A,Bp' and 'A,$p' are supported")
    end
    local number = 0
    for _, source in ipairs(sources(ctx, "sed", operands, input)) do
        for line in lines("sed", source) do
            number = number + 1
            if number > last then
                return
            elseif number >= first then
                out:line(line)
            end
        end
    end
end)

command("hexdump", "hexdump [-C] [-n LENGTH] [FILE]", function(ctx, args, input, out)
    local options, operands = parse("hexdump", args, "C", "n")
    local stop = options.n and to_integer("hexdump", "-n", options.n) or math.huge
    local source = sources(ctx, "hexdump", operands, input)[1]
    local file <close> = source.path and open_file("hexdump", source.path)
    local address = 0
    while address < stop do
        local size = math.min(HEX_ROW_BYTES, stop - address)
        local row = file and file:read(size) or source.text and source.text:sub(address + 1, address + size)
        if not row or row == "" then
            break
        end
        local hex = {}
        for i = 1, HEX_ROW_BYTES do
            hex[#hex + 1] = (i <= #row and string.format("%02x", row:byte(i)) or "  ") .. (i == HEX_ROW_BYTES / 2 and " " or "")
        end
        out:line(string.format("%08x  %s  |%s|", address, table.concat(hex, " "), (row:gsub("[^\32-\126]", "."))))
        address = address + #row
    end
    out:line(string.format("%08x", address))
end)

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
        return options.h and human(value) or tostring(value)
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

command("tasks", "tasks [-s cpu|stack|name|prio] [-n N] [-i MS]: CPU % of one core over MS (default 500)", function(_, args, _, out)
    local options = parse("tasks", args, nil, "sni")
    local sort = options.s or "cpu"
    if not ("|cpu|stack|name|prio|"):find("|" .. sort .. "|", 1, true) then
        fail("tasks: -s supports cpu, stack, name or prio")
    end
    local limit = options.n and to_integer("tasks", "-n", options.n, 1) or math.huge
    local system = need("system", "tasks")
    local tasks
    if system.cpu then
        local cpu, err = system.cpu({window_ms = options.i and to_integer("tasks", "-i", options.i, 1, 60000)})
        tasks = cpu and cpu.tasks or fail("tasks: %s", err and err.message or "unavailable")
    elseif options.i then
        fail("tasks: -i needs FreeRTOS run time statistics")
    elseif system.tasks then
        tasks = system.tasks()
    else
        fail("tasks: needs the FreeRTOS trace facility")
    end
    for _, task in ipairs(tasks) do
        task.cpu = task.cpu_percent or -1
    end
    local keys = {cpu = "cpu", stack = "stack_free_bytes", prio = "priority"}
    table.sort(tasks, function(a, b)
        local key = keys[sort]
        if key and a[key] ~= b[key] then
            return (a[key] < b[key]) == (sort == "stack")
        end
        return a.name < b.name
    end)
    out:line(string.format("%-16s %-9s %4s %4s %6s %8s", "NAME", "STATE", "PRIO", "CORE", "CPU%", "STACK"))
    for index, task in ipairs(tasks) do
        if index > limit then
            break
        end
        out:line(string.format("%-16s %-9s %4d %4s %6s %8d", task.name, task.state, task.priority, tostring(task.core or "-"),
            task.cpu >= 0 and string.format("%.1f", task.cpu) or "-", task.stack_free_bytes))
    end
end)

local function milliseconds(command, option, value)
    local seconds = tonumber(value)
    if not seconds or seconds < 0.1 or seconds > 10 then
        fail("%s: %s must be 0.1-10 seconds", command, option)
    end
    return math.floor(seconds * 1000)
end

command("ping", "ping [-c 1-20] [-i SECONDS] [-W SECONDS] [-s SIZE] HOST", function(_, args, _, out)
    local options, operands = parse("ping", args, nil, "ciWs")
    if #operands ~= 1 then
        fail("ping: expected one host")
    end
    local host = operands[1]
    local size = options.s and to_integer("ping", "-s", options.s, 0, 1400)
    local result, err = need("net", "ping").ping(host, {
        count = options.c and to_integer("ping", "-c", options.c, 1, 20),
        interval_ms = options.i and milliseconds("ping", "-i", options.i),
        timeout_ms = options.W and milliseconds("ping", "-W", options.W),
        size = size,
    })
    if not result then
        fail("ping: %s", err and err.message or "failed")
    end
    out:line(string.format("PING %s (%s): %d data bytes", host, result.address, size or 56))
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

command("cd", "cd [DIR]: set the base of relative paths for later commands", function(ctx, args)
    local _, operands = parse("cd", args)
    if #operands > 1 then
        fail("cd: too many arguments")
    end
    local path = resolve(ctx, operands[1] or ctx.storage.get_root_dir())
    local entry = ctx.storage.stat(path)
    if not entry or entry.type ~= "dir" then
        fail("cd: %s: No such directory", operands[1] or path)
    end
    ctx.cwd = path
end)

command("echo", "echo [-n] [TEXT...]: -n omits the newline", function(_, args, _, out)
    local newline = args[1] ~= "-n"
    out:write(table.concat(args, " ", newline and 1 or 2) .. (newline and "\n" or ""))
end)

command("touch", "touch FILE...: create missing files", function(ctx, args)
    local _, operands = parse("touch", args)
    if #operands == 0 then
        fail("touch: missing operand")
    end
    for _, operand in ipairs(operands) do
        open_file("touch", resolve(ctx, operand), "ab"):close()
    end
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
        local kind, entry = TEST_KINDS[args[1]], ctx.storage.stat(resolve(ctx, args[2]))
        result = entry ~= nil and (kind == "any" or entry.type == kind or
            (kind == "size" and entry.type == "file" and (tonumber(entry.size) or 1) > 0))
    elseif #args == 3 and (args[2] == "=" or args[2] == "!=") then
        result = (args[1] == args[3]) == (args[2] == "=")
    else
        fail("test: unsupported expression '%s'", table.concat(args, " "))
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

command("help", "help [COMMAND]", function(_, args, _, out)
    local _, operands = parse("help", args)
    if operands[1] then
        local entry = commands[operands[1]] or fail("help: no command '%s'", operands[1])
        out:line("usage: " .. entry.usage)
        return
    end
    for _, name in ipairs(order) do
        out:line(commands[name].usage)
    end
    out:line("Join commands with |, ;, && or ||; redirect with >, >>, <, 2> or 2>&1. Relative paths start at pwd.")
end)

-- Longest first so "2>&1" wins over "2>" and ">>" over ">".
local OPERATORS = {"1>&2", "2>&1", "1>>", "2>>", ">&2", "1>", "2>", "&&", "||", ">>", ";", "|", ">", "<", "\n"}
-- Each redirection sets descriptor fd to a file opened with mode, or to a copy of descriptor dup.
local REDIRECTS = {
    ["<"] = {fd = 0}, [">"] = {fd = 1, mode = "wb"}, ["1>"] = {fd = 1, mode = "wb"}, [">>"] = {fd = 1, mode = "ab"},
    ["1>>"] = {fd = 1, mode = "ab"}, ["2>"] = {fd = 2, mode = "wb"}, ["2>>"] = {fd = 2, mode = "ab"},
    ["2>&1"] = {fd = 2, dup = 1}, [">&2"] = {fd = 1, dup = 2}, ["1>&2"] = {fd = 1, dup = 2},
}

-- Split a line into word tokens {text, glob} and operator tokens {op}; "#" at a word start comments out the line.
local function tokenize(line)
    local tokens, word, glob, i = {}, nil, false, 1
    local function finish()
        if word then
            tokens[#tokens + 1] = {text = table.concat(word), glob = glob}
            word, glob = nil, false
        end
    end
    local function append(text)
        word = word or {}
        word[#word + 1] = text
    end
    while i <= #line do
        local c = line:sub(i, i)
        if c == "'" then
            local close = line:find("'", i + 1, true) or fail("sh: unterminated single quote")
            append(line:sub(i + 1, close - 1))
            i = close + 1
        elseif c == '"' then
            append("")
            i = i + 1
            while line:sub(i, i) ~= '"' do
                local d = line:sub(i, i)
                if d == "" then
                    fail("sh: unterminated double quote")
                end
                local escaped = d == "\\" and line:sub(i + 1, i + 1):match('["\\\n]')
                if escaped ~= "\n" then
                    append(escaped or d)
                end
                i = i + (escaped and 2 or 1)
            end
            i = i + 1
        elseif c == "\\" then
            local escaped = i < #line and line:sub(i + 1, i + 1) or fail("sh: trailing backslash")
            if escaped ~= "\n" then
                append(escaped)
            end
            i = i + 2
        elseif c == "#" and not word then
            i = line:find("\n", i, true) or #line + 1
        elseif c:match("[;&|<>\n]") or (not word and line:find("^%d+[<>]", i)) then
            finish()
            local op
            for _, candidate in ipairs(OPERATORS) do
                if line:sub(i, i + #candidate - 1) == candidate then
                    op = candidate
                    break
                end
            end
            -- Reject what bash would read differently: background &, other descriptors, |&, here-docs, >| and <>.
            local rest, redirect = op and line:sub(i + #op, i + #op + 1) or "", REDIRECTS[op]
            if not op or (rest:match("^&") and rest ~= "&&") or (redirect and redirect.dup and rest:match("^[^%s;&|<>]")) or
                    (redirect and not redirect.dup and rest:match("^[<>|]")) then
                fail("sh: unsupported operator near '%s' (quote literal text)", line:sub(i, i + (op and #op or 1)))
            end
            tokens[#tokens + 1] = {op = op}
            i = i + #op
        elseif c:match("%s") then
            finish()
            i = i + 1
        elseif c:match("[`$()]") then
            fail("sh: unquoted '%s' is not supported (quote literal text)", c)
        else
            glob = glob or c == "*" or c == "?"
            append(c)
            i = i + 1
        end
    end
    finish()
    return tokens
end

-- Build {op, pipeline} items; each stage holds its words and its redirections in source order.
local function parse_line(tokens)
    local list, pipeline, stage, i = {}, {}, {words = {}, redirects = {}}, 1
    local item = {pipeline = pipeline}
    local function close_stage(op)
        if #stage.words == 0 then
            fail("sh: missing command before '%s'", op)
        end
        pipeline[#pipeline + 1], stage = stage, {words = {}, redirects = {}}
    end
    while i <= #tokens do
        local token = tokens[i]
        local redirect = REDIRECTS[token.op]
        if token.text then
            stage.words[#stage.words + 1] = token
        elseif redirect and redirect.dup then
            stage.redirects[#stage.redirects + 1] = redirect
        elseif redirect then
            local target = tokens[i + 1]
            if not target or not target.text then
                fail("sh: '%s' needs a file", token.op)
            end
            stage.redirects[#stage.redirects + 1] = {fd = redirect.fd, mode = redirect.mode, path = target.text}
            i = i + 1
        elseif token.op == "|" then
            close_stage("|")
        elseif token.op ~= "\n" or #stage.words > 0 or #stage.redirects > 0 then
            close_stage(token.op == "\n" and "newline" or token.op)
            list[#list + 1] = item
            pipeline = {}
            item = {op = token.op == "\n" and ";" or token.op, pipeline = pipeline}
        end
        -- Otherwise a line break is blank or continues after |, && or ||.
        i = i + 1
    end
    if #stage.words > 0 then
        pipeline[#pipeline + 1] = stage
    elseif #stage.redirects > 0 then
        fail("sh: redirection without a command")
    elseif #pipeline > 0 or (item.op and item.op ~= ";") then
        fail("sh: missing command after '%s'", #pipeline > 0 and "|" or item.op)
    end
    if #pipeline > 0 then
        list[#list + 1] = item
    elseif #list == 0 then
        fail("sh: empty command")
    end
    return list
end

-- Expand unquoted * and ? in the last path component; an unmatched glob stays literal.
local function expand(ctx, words)
    local argv = {}
    for _, word in ipairs(words) do
        local dir, name = word.text:match("^(.*/)([^/]*)$")
        dir, name = dir or "", name or word.text
        local before = #argv
        if word.glob and not dir:find("[*?]") and name:find("[*?]") then
            local path = resolve(ctx, dir == "" and "." or dir)
            local entry = ctx.storage.stat(path)
            for _, child in ipairs(entry and entry.type == "dir" and listdir(ctx, "sh", path) or {}) do
                if child.name:find(glob_pattern(name)) and (child.name:sub(1, 1) ~= "." or name:sub(1, 1) == ".") then
                    argv[#argv + 1] = dir .. child.name
                end
            end
        end
        if #argv == before then
            argv[#argv + 1] = word.text
        end
    end
    return argv
end

-- storage raises for paths outside the runtime policy; report those as command failures.
local function checked(fn)
    return function(path, ...)
        local ok, result, detail = pcall(fn, path, ...)
        if not ok then
            fail("cannot access '%s': %s", tostring(path), tostring(result))
        end
        return result, detail
    end
end

local function new_context(options)
    local storage = need("storage", "sh")
    local cwd = options.cwd or storage.get_root_dir()
    if type(cwd) ~= "string" or cwd:sub(1, 1) ~= "/" then
        fail("sh: cwd must be an absolute path")
    end
    local guarded = setmetatable({stat = checked(storage.stat), remove_tree = checked(storage.remove_tree)}, {__index = storage})
    return {storage = guarded, cwd = normalize(cwd)}
end

-- Apply redirections in order to streams {stdout, stderr}; return the redirected stdin text, if any.
local function redirect(ctx, redirects, streams, files)
    local input
    for _, item in ipairs(redirects) do
        if item.dup then
            streams[item.fd] = streams[item.dup]
        elseif item.fd == 0 then
            input = item.path == DEV_NULL and "" or read_file("sh", resolve(ctx, item.path), PIPE_MAX_BYTES) or
                fail("sh: %s exceeds %d bytes", item.path, PIPE_MAX_BYTES)
        elseif item.path == DEV_NULL then
            streams[item.fd] = NullSink
        else
            local file = open_file("sh", resolve(ctx, item.path), item.mode)
            files[#files + 1] = file
            streams[item.fd] = setmetatable({file = file, path = item.path}, FileSink)
        end
    end
    return input
end

-- Messages are best effort: a full sink already records its truncation.
local function emit(ctx, target, message)
    ctx.message = message
    pcall(target.line, target, message)
end

-- Run one stage writing to out; return its exit status. Failure messages go to the stage's stderr.
local function run_stage(ctx, stage, input, out)
    local streams, files, name = {out, ctx.stderr}, {}, nil
    local ok, status, message = pcall(function()
        local argv = stage.argv or expand(ctx, stage.words)
        name = argv[1]
        input = redirect(ctx, stage.redirects or {}, streams, files) or input
        local entry = commands[name]
        if not entry then
            return STATUS_NOT_FOUND, string.format("sh: %s: command not found (run 'help')", name)
        end
        local args = table.move(argv, 2, #argv, 1, {})
        for _, arg in ipairs(args) do
            if arg == "--help" then
                entry, args = commands.help, {name}
                break
            end
        end
        local result = entry.run(ctx, args, input, streams[1])
        return math.type(result) == "integer" and result or 0
    end)
    if not ok then
        if status == Full then
            status, message = STATUS_FAILURE, string.format("sh: output of '%s' exceeds %d bytes; filter it earlier", name, PIPE_MAX_BYTES)
        elseif getmetatable(status) == ShError then
            status, message = STATUS_FAILURE, status.message
        else
            for _, file in ipairs(files) do
                file:close()
            end
            error(status, 0)
        end
    end
    if message then
        emit(ctx, streams[2], message)
    end
    for _, file in ipairs(files) do
        local closed, err = file:close()
        if not closed then
            status = STATUS_FAILURE
            emit(ctx, ctx.stderr, "sh: " .. tostring(err))
        end
    end
    return status
end

local function run_pipeline(ctx, pipeline)
    local input, status
    for index, stage in ipairs(pipeline) do
        local out = index == #pipeline and ctx.stdout or sink(PIPE_MAX_BYTES, true)
        status = run_stage(ctx, stage, input, out)
        if out ~= ctx.stdout then
            if out.truncated then
                return status
            end
            input = out:text()
        end
    end
    return status
end

local function run_list(ctx, list)
    local status = 0
    for _, item in ipairs(list) do
        if item.op == nil or item.op == ";" or (item.op == "&&") == (status == 0) then
            ctx.message = nil
            status = run_pipeline(ctx, item.pipeline)
        end
    end
    return status
end

-- Run the command list from build(). merged sends stderr into stdout as sh.run does; otherwise lost
-- stdout makes a successful status 1, as the caller cannot tell the text is incomplete.
local function output_limit()
    local limit = assert(require("runtime").context()).max_inline_result_bytes
    return limit - limit // INLINE_HEADROOM_DIVISOR
end

local function shell(build, options, merged)
    local max_bytes = output_limit()
    local ctx = {stdout = sink(max_bytes)}
    ctx.stderr = merged and ctx.stdout or sink(max_bytes)
    local ok, status = pcall(function()
        local list = build()
        local base = new_context(options)
        ctx.storage, ctx.cwd = base.storage, base.cwd
        return run_list(ctx, list)
    end)
    if not ok then
        if getmetatable(status) ~= ShError then
            error(status, 0)
        end
        emit(ctx, ctx.stderr, status.message)
        status = STATUS_USAGE
    end
    local notes = ctx.stderr.parts
    if ctx.stdout.truncated then
        local kept = ctx.stdout.size
        notes[#notes + 1] = string.format("%s[output truncated at %d of %d bytes; append '| tail -c +%d' to read the rest, "
            .. "or narrow it with grep or sed -n]\n", merged and "\n" or "", kept, ctx.stdout.total, kept + 1)
        status = (merged or status ~= 0) and status or STATUS_FAILURE
    end
    if not merged and ctx.stderr.truncated then
        notes[#notes + 1] = string.format("\n[stderr truncated at %d bytes]\n", max_bytes)
    end
    return ctx, status
end

local function result(ctx, status)
    local output = ctx.stdout:text()
    if status == 0 then
        return output
    end
    return nil, {code = "command_failed", message = ctx.message or "exit status " .. status, status = status, output = output}
end

local function protected(fn, ...)
    local ok, result = pcall(fn, ...)
    if ok then
        return result
    elseif getmetatable(result) == ShError then
        return nil, {code = "command_failed", message = result.message}
    end
    error(result, 0)
end

local RUN_OPTIONS = {cwd = true}
local EDIT_OPTIONS = {cwd = true, all = true}

local function check_options(options, allowed)
    if options ~= nil and type(options) ~= "table" then
        error("options must be a table", 3)
    end
    for key in pairs(options or {}) do
        if not allowed[key] then
            error("unknown option '" .. tostring(key) .. "'", 3)
        end
    end
    return options or {}
end

local function check_command(command_line)
    if type(command_line) ~= "string" then
        error("command must be a string", 3)
    end
    return function()
        return parse_line(tokenize(command_line))
    end
end

function M.run(command_line, options)
    local build = check_command(command_line)
    return result(shell(build, check_options(options, RUN_OPTIONS), true))
end

function M.execute(command_line, options)
    local build = check_command(command_line)
    local ctx, status = shell(build, check_options(options, RUN_OPTIONS), false)
    return ctx.stdout:text(), ctx.stderr:text(), status
end

function M.edit(path, old, new, options)
    if type(path) ~= "string" or type(old) ~= "string" or old == "" or type(new) ~= "string" then
        error("edit expects path, non-empty old text and new text strings", 2)
    end
    options = check_options(options, EDIT_OPTIONS)
    return protected(function()
        local ctx = new_context(options)
        local target = resolve(ctx, path)
        local data = read_file("edit", target, EDIT_MAX_BYTES) or fail("edit: %s exceeds %d bytes", path, EDIT_MAX_BYTES)
        local parts, position, count = {}, 1, 0
        for first, last in function() return data:find(old, position, true) end do
            count = count + 1
            parts[#parts + 1] = data:sub(position, first - 1) .. new
            position = last + 1
        end
        if count == 0 or (count > 1 and not options.all) then
            fail(count == 0 and "edit: old text not found in %s" or "edit: old text occurs %d times in %s; add context or pass {all = true}",
                count == 0 and path or count, path)
        end
        parts[#parts + 1] = data:sub(position)
        local result = table.concat(parts)
        -- FAT rename does not replace, so keep the original as a backup until the new file is in place; a stale temp is overwritten.
        local temp, backup = target .. EDIT_NEW_SUFFIX, target .. EDIT_OLD_SUFFIX
        if ctx.storage.stat(backup) then
            fail("edit: remove the leftover %s first", backup)
        end
        local file <close> = open_file("edit", temp, "wb")
        local written, err = file:write(result)
        local closed, close_err = file:close()
        local ok = written and closed
        err = err or close_err
        if ok then
            ok, err = os.rename(target, backup)
        end
        if ok then
            ok, err = os.rename(temp, target)
            if not ok and not os.rename(backup, target) then
                fail("edit: installing %s failed (%s); original kept at %s", path, tostring(err), backup)
            end
        end
        local leftover = ok and backup or temp
        local removed, remove_err = os.remove(leftover)
        if not ok then
            fail("edit: writing %s: %s", path, tostring(err))
        elseif not removed then
            fail("edit: %s updated but %s remains: %s", path, leftover, tostring(remove_err))
        end
        return {replacements = count, bytes = #result}
    end)
end

-- sh.<command>(arg, ...) runs one command with literal arguments: no quoting or globbing.
return setmetatable(M, {__index = function(_, name)
    if commands[name] then
        return function(...)
            local args = table.pack(...)
            for i = 1, args.n do
                if type(args[i]) ~= "string" then
                    error("arguments must be strings", 2)
                end
            end
            local list = {{pipeline = {{argv = {name, table.unpack(args, 1, args.n)}}}}}
            return result(shell(function() return list end, {}, true))
        end
    end
end})
