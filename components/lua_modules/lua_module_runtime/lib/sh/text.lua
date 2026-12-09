-- Text commands of the sh library.
local core = require("sh.core")
local command, fail, parse = core.command, core.fail, core.parse

local HEX_ROW_BYTES = 16

command("echo", "echo [-n] [TEXT...]: -n omits the newline", function(_, args, _, out)
    local newline = args[1] ~= "-n"
    out:write(table.concat(args, " ", newline and 1 or 2) .. (newline and "\n" or ""))
end)

command("wc", "wc [-lwc] [FILE...]", function(ctx, args, input, out)
    local options, operands = parse("wc", args, "lwc")
    local all = not (options.l or options.w or options.c)
    local list, totals = core.sources(ctx, "wc", operands, input), {0, 0, 0}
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
            local file <close> = core.open_file("wc", source.path)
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

command("grep", "grep [-ivnclFr] [-m N] [-e PATTERN | PATTERN] [FILE...]: Lua patterns, -F literal, -r directories", function(ctx, args, input, out)
    local options, operands = parse("grep", args, "ivnclFr", "me")
    local pattern = options.e or table.remove(operands, 1) or fail("grep: missing pattern")
    local plain = options.F == true
    if options.i then
        pattern = plain and pattern:lower() or core.lower_pattern(pattern)
    end
    local ok, err = pcall(string.find, "", pattern, 1, plain)
    if not ok then
        fail("grep: invalid pattern: %s", tostring(err))
    end
    local max_count = options.m and core.to_integer("grep", "-m", options.m, 1)
    local list = {}
    if not options.r then
        list = core.sources(ctx, "grep", operands, input)
    end
    for _, operand in ipairs(options.r and (#operands > 0 and operands or {ctx.cwd}) or {}) do
        local path = core.resolve(ctx, operand)
        local entry = ctx.storage.stat(path) or fail("grep: %s: No such file or directory", operand)
        if entry.type ~= "dir" then
            list[#list + 1] = {label = operand, path = path}
        else
            core.walk(ctx, "grep", path, core.WALK_MAX_DEPTH, function(child, item)
                if item.type == "file" then
                    list[#list + 1] = {label = child, path = child}
                end
            end)
        end
    end
    local prefix, selected = #list > 1 or options.r, false
    for _, source in ipairs(list) do
        local matches, number = 0, 0
        for line in core.lines("grep", source) do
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
    for _, source in ipairs(core.sources(ctx, "sort", operands, input)) do
        for line in core.lines("sort", source) do
            bytes = bytes + #line + 1
            if bytes > core.PIPE_MAX_BYTES then
                fail("sort: input exceeds %d bytes", core.PIPE_MAX_BYTES)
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
    for _, source in ipairs(core.sources(ctx, "uniq", operands, input)) do
        for line in core.lines("uniq", source) do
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
    for _, source in ipairs(core.sources(ctx, "cut", operands, input)) do
        for line in core.lines("cut", source) do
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
    for _, source in ipairs(core.sources(ctx, "sed", operands, input)) do
        for line in core.lines("sed", source) do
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
    local stop = options.n and core.to_integer("hexdump", "-n", options.n) or math.huge
    local source = core.sources(ctx, "hexdump", operands, input)[1]
    local file <close> = source.path and core.open_file("hexdump", source.path)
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
