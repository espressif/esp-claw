-- File commands of the sh library.
local core = require("sh.core")
local command, fail, parse, resolve = core.command, core.fail, core.parse, core.resolve

local DEFAULT_LINES = 10

command("pwd", "pwd: print the base of relative paths", function(ctx, args, _, out)
    parse("pwd", args)
    out:line(ctx.cwd)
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

local function ls_line(entry, name, options)
    local suffix = entry.type == "dir" and "/" or ""
    if not options.l then
        return name .. suffix
    end
    local size = entry.type == "dir" and "-" or options.h and core.human(entry.size) or tostring(entry.size or 0)
    local mtime = type(entry.mtime) == "number" and os.date("%Y-%m-%d %H:%M", entry.mtime) or "-"
    local kind = entry.type == "dir" and "d" or entry.type == "file" and "-" or "?"
    return string.format("%s %10s %s %s%s", kind, size, mtime, name, suffix)
end

local function ls_dir(ctx, path, label, options, out, state)
    if state.need_gap then
        out:write("\n")
    end
    state.need_gap = true
    if state.show_header then
        out:line(label .. ":")
    end
    local subdirs = {}
    local base = label == "/" and "" or label:gsub("/+$", "")
    for _, child in ipairs(core.listdir(ctx, "ls", path)) do
        if options.a or child.name:sub(1, 1) ~= "." then
            state.entries = state.entries + 1
            if state.entries > core.WALK_MAX_ENTRIES then
                fail("ls: more than %d entries under %s; narrow the path", core.WALK_MAX_ENTRIES, state.root_label)
            end
            out:line(ls_line(child, child.name, options))
            if options.R and child.type == "dir" and state.depth < core.WALK_MAX_DEPTH then
                subdirs[#subdirs + 1] = {path = core.join(path, child.name), label = base .. "/" .. child.name}
            end
        end
    end
    if options.R then
        state.depth = state.depth + 1
        for _, sub in ipairs(subdirs) do
            ls_dir(ctx, sub.path, sub.label, options, out, state)
        end
        state.depth = state.depth - 1
    end
end

command("ls", "ls [-alhR] [PATH...]: -l long, -a dot files, -h human sizes, -R recursive", function(ctx, args, _, out)
    local options, operands = parse("ls", args, "alhR")
    local default_root = #operands == 0
    operands = default_root and {"."} or operands
    local state = {show_header = #operands > 1 or options.R, need_gap = false, entries = 0, depth = 0}
    for _, operand in ipairs(operands) do
        local label = default_root and (options.R and "." or ctx.cwd) or operand
        local path = resolve(ctx, operand)
        local entry, detail = ctx.storage.stat(path)
        if not entry then
            fail("ls: cannot access '%s': %s", operand, detail and detail.message or "not found")
        elseif entry.type ~= "dir" then
            if state.need_gap then
                out:write("\n")
            end
            state.need_gap = true
            out:line(ls_line(entry, operand, options))
        else
            state.root_label = operand
            ls_dir(ctx, path, label, options, out, state)
        end
    end
end)

command("cat", "cat [-n] [FILE...]: -n numbers lines", function(ctx, args, input, out)
    local options, operands = parse("cat", args, "n")
    local number = 0
    for _, source in ipairs(core.sources(ctx, "cat", operands, input)) do
        if options.n then
            for line in core.lines("cat", source) do
                number = number + 1
                out:write(string.format("%6d\t%s\n", number, line))
            end
        elseif source.text then
            out:write(source.text)
        else
            local file <close> = core.open_file("cat", source.path)
            for chunk in file:lines(core.CHUNK_BYTES) do
                out:write(chunk)
            end
        end
    end
end)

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

command("head", "head [-n N | -N] [-c BYTES] [FILE...]", function(ctx, args, input, out)
    local options, operands = parse("head", count_shorthand(args), nil, "nc")
    local list = core.sources(ctx, "head", operands, input)
    local count = core.to_integer("head", options.c and "-c" or "-n", options.c or options.n or DEFAULT_LINES)
    for index, source in ipairs(list) do
        core.banner(out, list, index)
        if options.c then
            local file <close> = source.path and core.open_file("head", source.path)
            out:write(file and (file:read(count) or "") or source.text:sub(1, count))
        else
            local remaining = count
            for line in core.lines("head", source) do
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
    local list = core.sources(ctx, "tail", operands, input)
    if options.c then
        local start = core.to_integer("tail", "-c", options.c:match("^%+(%d+)$") or core.usage("tail: -c takes +K, got '%s'", options.c), 1)
        for index, source in ipairs(list) do
            core.banner(out, list, index)
            if source.text then
                out:write(source.text:sub(start))
            else
                local file <close> = core.open_file("tail", source.path)
                file:seek("set", start - 1)
                for chunk in file:lines(core.CHUNK_BYTES) do
                    out:write(chunk)
                end
            end
        end
        return
    end
    local count = tostring(options.n or DEFAULT_LINES)
    local from = count:sub(1, 1) == "+" and core.to_integer("tail", "-n", count:sub(2), 1)
    local keep = not from and core.to_integer("tail", "-n", count)
    for index, source in ipairs(list) do
        core.banner(out, list, index)
        local ring, total = {}, 0
        for line in core.lines("tail", source) do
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

local function mkdir(ctx, path)
    local ok, made, err = pcall(ctx.storage.mkdir, path)
    if not ok or not made then
        fail("mkdir: cannot create '%s': %s", path, tostring(not ok and made or err))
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

command("touch", "touch FILE...: create missing files", function(ctx, args)
    local _, operands = parse("touch", args)
    if #operands == 0 then
        fail("touch: missing operand")
    end
    for _, operand in ipairs(operands) do
        core.open_file("touch", resolve(ctx, operand), "ab"):close()
    end
end)

-- Copy or move targets: DEST itself, or DEST/basename(SOURCE) when DEST is a directory.
local function targets(ctx, command_name, operands)
    if #operands < 2 then
        fail("%s: missing destination operand", command_name)
    end
    local dest = resolve(ctx, operands[#operands])
    local dest_entry = ctx.storage.stat(dest)
    local into = dest_entry and dest_entry.type == "dir"
    if #operands > 2 and not into then
        fail("%s: target '%s' is not a directory", command_name, operands[#operands])
    end
    local list = {}
    for i = 1, #operands - 1 do
        local source = resolve(ctx, operands[i])
        local entry = ctx.storage.stat(source) or fail("%s: cannot stat '%s': No such file or directory", command_name, operands[i])
        local target = into and core.join(dest, core.basename(source)) or dest
        -- FATFS paths are case-insensitive, so a case-only difference still names the source.
        if target:lower() == source:lower() then
            fail("%s: '%s' and '%s' are the same file", command_name, operands[i], operands[#operands])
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
        local input <close> = core.open_file("cp", item.source)
        local output <close> = core.open_file("cp", item.target, "wb")
        local ok, err = true, nil
        for chunk in input:lines(core.CHUNK_BYTES) do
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

local function blocks_1k(bytes)
    local value = tonumber(bytes) or 0
    if math.type(value) == "integer" then
        return tostring(value // 1024)
    end
    return string.format("%.0f", math.floor(value / 1024))
end

command("df", "df [-h]: DATA storage (1K-blocks, -h human sizes)", function(ctx, args, _, out)
    local options = parse("df", args, "h")
    local space = ctx.storage.get_free_space()
    local function size(value)
        return options.h and core.human(value) or blocks_1k(value)
    end
    local total = tonumber(space.total) or 0
    local used = tonumber(space.used) or 0
    -- Divide before scaling so 32-bit Lua integers do not overflow on >20 MiB used space.
    local use_percent = total > 0 and (used / total * 100) or 0
    local size_label = options.h and "Size" or "1K-blocks"
    local avail_label = options.h and "Avail" or "Available"
    out:line(string.format("%-10s %10s %10s %10s %5s %s", "Filesystem", size_label, "Used", avail_label, "Use%", "Mounted on"))
    out:line(string.format("%-10s %10s %10s %10s %4.0f%% %s", "data", size(space.total), size(space.used), size(space.free),
        use_percent, ctx.storage.get_root_dir()))
end)

local function du_size(bytes, options)
    return options.h and core.human(bytes) or tostring(bytes)
end

local function du_dir(ctx, path, label, options, out, state)
    local total = 0
    local base = label == "/" and "" or label:gsub("/+$", "")
    for _, child in ipairs(core.listdir(ctx, "du", path)) do
        state.entries = state.entries + 1
        if state.entries > core.WALK_MAX_ENTRIES then
            fail("du: more than %d entries under %s; narrow the path", core.WALK_MAX_ENTRIES, state.root_label)
        end
        if child.type == "dir" then
            if state.depth < core.WALK_MAX_DEPTH then
                state.depth = state.depth + 1
                total = total + du_dir(ctx, core.join(path, child.name), base .. "/" .. child.name, options, out, state)
                state.depth = state.depth - 1
            end
        else
            total = total + (tonumber(child.size) or 0)
        end
    end
    if not options.s or state.depth == 0 then
        out:line(string.format("%s\t%s", du_size(total, options), label))
    end
    return total
end

command("du", "du [-sh] [PATH...]: -s summary only, -h human sizes", function(ctx, args, _, out)
    local options, operands = parse("du", args, "sh")
    operands = #operands > 0 and operands or {"."}
    for _, operand in ipairs(operands) do
        local path = resolve(ctx, operand)
        local entry, detail = ctx.storage.stat(path)
        if not entry then
            fail("du: cannot access '%s': %s", operand, detail and detail.message or "not found")
        elseif entry.type ~= "dir" then
            out:line(string.format("%s\t%s", du_size(tonumber(entry.size) or 0, options), operand))
        else
            local state = {root_label = operand, entries = 0, depth = 0}
            du_dir(ctx, path, operand, options, out, state)
        end
    end
end)

-- Tests that take a value; -print, the default action, takes none.
local FIND_TESTS = {["-name"] = true, ["-iname"] = true, ["-type"] = true, ["-maxdepth"] = true}
local FIND_PRINT = "-print"

command("find", "find [PATH...] [-name GLOB] [-iname GLOB] [-type f|d] [-maxdepth N] [-print]", function(ctx, args, _, out)
    local roots, tests, max_depth, i = {}, {}, core.WALK_MAX_DEPTH, 1
    while i <= #args and args[i]:sub(1, 1) ~= "-" do
        roots[#roots + 1], i = args[i], i + 1
    end
    while i <= #args do
        local test, value, step = args[i], args[i + 1], 2
        if test == FIND_PRINT then
            step = 1
        elseif not FIND_TESTS[test] then
            core.usage("find: unsupported '%s' (see 'find --help')", test)
        elseif not value then
            core.usage("find: missing argument to '%s'", test)
        elseif test == "-name" or test == "-iname" then
            tests[test] = core.glob_pattern(test == "-iname" and value:lower() or value)
        elseif test == "-type" and (value == "f" or value == "d") then
            tests.type = value == "f" and "file" or "dir"
        elseif test == "-maxdepth" then
            max_depth = core.to_integer("find", "-maxdepth", value, 0, core.WALK_MAX_DEPTH)
        else
            core.usage("find: unsupported '%s %s' (see 'find --help')", test, value)
        end
        i = i + step
    end
    local function visit(path, entry)
        local name = core.basename(path)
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
            core.walk(ctx, "find", path, max_depth, visit)
        end
    end
end)
