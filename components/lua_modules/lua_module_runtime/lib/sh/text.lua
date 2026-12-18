-- Text commands of the sh library.
local core = require("sh.core")
local runtime = require("runtime")
local command, fail, parse = core.command, core.fail, core.parse

local HEX_ROW_BYTES = 16
local CONTEXT_MAX_LINES = 1000
local WORD_CHAR = "[%w_]"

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

local function compile_regex(name, pattern, options)
    local regex, err = runtime.regex(pattern, options)
    return regex or fail("%s: %s", name, err.message)
end

-- Leftmost, then longest, match of any pattern at or after init.
local function find_any(text, grep, init)
    local best_first, best_last
    for _, pattern in ipairs(grep.patterns) do
        local first, last
        if grep.plain then
            first, last = text:find(pattern, init, true)
        else
            first, last = pattern:find(text, init)
        end
        if first and (not best_first or first < best_first or (first == best_first and last > best_last)) then
            best_first, best_last = first, last
        end
    end
    return best_first, best_last
end

local function find_match(text, grep, init)
    while init <= #text + 1 do
        local first, last = find_any(text, grep, init)
        if not first or not grep.options.w or
                not (text:sub(first - 1, first - 1):find(WORD_CHAR) or text:sub(last + 1, last + 1):find(WORD_CHAR)) then
            return first, last
        end
        init = first + 1
    end
end

local function compile_grep(options, operands)
    local plain = options.F == true
    local grep = {options = options, plain = plain, patterns = {}}
    local syntax = {basic = not (options.E or options.P), icase = options.i == true}
    for _, pattern in ipairs(options.e or {table.remove(operands, 1) or fail("grep: missing pattern")}) do
        grep.patterns[#grep.patterns + 1] = not plain and compile_regex("grep", pattern, syntax) or
            options.i and pattern:lower() or pattern
    end
    local function context(option)
        return options[option] and core.to_integer("grep", "-" .. option, options[option], 0, CONTEXT_MAX_LINES)
    end
    local summary = options.c or options.l or options.q or options.o
    grep.before = not summary and (context("B") or context("C")) or 0
    grep.after = not summary and (context("A") or context("C")) or 0
    grep.max_count = options.m and core.to_integer("grep", "-m", options.m, 1)
    return grep
end

local function grep_sources(ctx, options, operands, input)
    if not options.r then
        return core.sources(ctx, "grep", operands, input)
    end
    local list = {}
    for _, operand in ipairs(#operands > 0 and operands or {ctx.cwd}) do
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
    return list
end

-- Search one source; return its count of selected lines. Selected lines use ':' and context lines '-'
-- after the label and line number; '--' separates groups that are not adjacent.
local function grep_source(source, grep, state, out)
    local o, matches, number, last_printed, after_left, held, stopped = grep.options, 0, 0, -1, 0, {}, false
    local function emit(n, text, separator)
        if (grep.before > 0 or grep.after > 0) and state.printed and n ~= last_printed + 1 then
            out:line("--")
        end
        state.printed, last_printed = true, n
        out:line((state.prefix and source.label .. separator or "") .. (o.n and n .. separator or "") .. text)
    end
    for line in core.lines("grep", source) do
        number = number + 1
        local subject = o.i and grep.plain and line:lower() or line
        local first, last = nil, nil
        if not stopped then
            first, last = find_match(subject, grep, 1)
        end
        if not stopped and (first ~= nil) ~= (o.v == true) then
            matches = matches + 1
            if o.q or o.l then
                break
            elseif not o.c and line:find("\0", 1, true) then
                out:line("Binary file " .. source.label .. " matches")
                break
            elseif o.o then
                while first do
                    if last >= first then
                        emit(number, line:sub(first, last), ":")
                    end
                    first, last = find_match(subject, grep, math.max(last + 1, first + 1))
                end
            elseif not o.c then
                for _, item in ipairs(held) do
                    emit(item.number, item.text, "-")
                end
                held, after_left = {}, grep.after
                emit(number, line, ":")
            end
            stopped = grep.max_count ~= nil and matches >= grep.max_count
        elseif after_left > 0 then
            emit(number, line, "-")
            after_left = after_left - 1
        elseif stopped then
            break
        elseif grep.before > 0 then
            held[#held + 1] = {number = number, text = line}
            if #held > grep.before then
                table.remove(held, 1)
            end
        end
    end
    if o.q then
        return matches
    elseif o.l and matches > 0 then
        out:line(source.label)
    elseif o.c then
        out:line((state.prefix and source.label .. ":" or "") .. matches)
    end
    return matches
end

command("grep", "grep [-ivnclqowhHFEPr] [-m N] [-A N] [-B N] [-C N] [-e PATTERN]... [PATTERN] [FILE...]: POSIX basic regex, "
    .. "-E extended (-P too), -F literal, -w whole words, -o matched parts, -q status only, -r directories", function(ctx, args, input, out)
    local options, operands = parse("grep", args, "ivnclqowhHFEPr", "mABCe", "e")
    local grep = compile_grep(options, operands)
    local list = grep_sources(ctx, options, operands, input)
    local state = {prefix = not options.h and (options.H or #list > 1 or options.r)}
    local selected = false
    for _, source in ipairs(list) do
        selected = grep_source(source, grep, state, out) > 0 or selected
        if selected and options.q then
            break
        end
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

local HUMAN_UNITS = {b = 1, k = 1024, m = 1024 ^ 2, g = 1024 ^ 3, t = 1024 ^ 4, p = 1024 ^ 5}

local function human_number(text)
    local number, unit = text:match("^%s*([+-]?%d*%.?%d+)%s*([bBkKmMgGtTpP]?)")
    local value = tonumber(number)
    return value and value * (HUMAN_UNITS[unit:lower()] or 1) or 0
end

command("sort", "sort [-rnuh] [-k N[,M]] [-t SEP] [FILE...]", function(ctx, args, input, out)
    local options, operands = parse("sort", args, "rnuh", "kt")
    if options.t and #options.t ~= 1 then
        core.usage("sort: -t takes one character")
    end
    local first, last = (options.k or "1"):match("^(%d+),?(%d*)$")
    first, last = tonumber(first), tonumber(last)
    if not first or first < 1 then
        core.usage("sort: invalid key '%s'", options.k)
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
            if options.h then
                key = human_number(key)
            elseif options.n then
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
            core.usage("cut: invalid range '%s'", item)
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

-- Read text up to an unescaped delimiter; `\DELIM` becomes DELIM and other escapes stay for the caller.
local function delimited(script, i, delimiter)
    local parts = {}
    while true do
        local c = script:sub(i, i)
        if c == "" or c == "\n" then
            fail("sed: unterminated '%s' expression", delimiter)
        elseif c == delimiter then
            return table.concat(parts), i + 1
        elseif c == "\\" and script:sub(i + 1, i + 1) ~= "" then
            local escaped = script:sub(i + 1, i + 1)
            parts[#parts + 1] = escaped == delimiter and escaped or c .. escaped
            i = i + 2
        else
            parts[#parts + 1] = c
            i = i + 1
        end
    end
end

local function sed_pattern(pattern, extended)
    return compile_regex("sed", pattern, {basic = not extended})
end

-- Parse a sed replacement into literal strings and capture numbers: 0 for & and \0, 1-9 for \1-\9;
-- \n and \t are control characters.
local function sed_replacement(text)
    local parts, literal, i = {}, {}, 1
    local function flush()
        if #literal > 0 then
            parts[#parts + 1], literal = table.concat(literal), {}
        end
    end
    while i <= #text do
        local c = text:sub(i, i)
        if c == "\\" and i < #text then
            local escaped = text:sub(i + 1, i + 1)
            if escaped:match("%d") then
                flush()
                parts[#parts + 1] = tonumber(escaped)
            else
                literal[#literal + 1] = escaped == "n" and "\n" or escaped == "t" and "\t" or escaped
            end
            i = i + 2
        elseif c == "&" then
            flush()
            parts[#parts + 1] = 0
            i = i + 1
        else
            literal[#literal + 1] = c
            i = i + 1
        end
    end
    flush()
    return parts
end

-- match holds the find results: first, last, then the captures.
local function sed_expand(replacement, text, match)
    local out = {}
    for i, part in ipairs(replacement) do
        if part == 0 then
            out[i] = text:sub(match[1], match[2])
        elseif type(part) == "number" then
            out[i] = match[part + 2] or ""
        else
            out[i] = part
        end
    end
    return table.concat(out)
end

-- Replace the first or every match. As in sed, an empty match right after a previous match is skipped.
local function sed_gsub(item, text)
    local parts, position, count, previous_end = {}, 1, 0, nil
    while position <= #text + 1 do
        local match = table.pack(item.pattern:find(text, position))
        local first, last = match[1], match[2]
        if not first then
            break
        end
        local skip = last < first and first == previous_end
        if not skip then
            parts[#parts + 1] = text:sub(position, first - 1) .. sed_expand(item.replacement, text, match)
            count = count + 1
        end
        if last < first then
            parts[#parts + 1] = text:sub(first, first)
            position, previous_end = first + 1, nil
        else
            position, previous_end = last + 1, last + 1
        end
        if not skip and not item.global then
            break
        end
    end
    parts[#parts + 1] = text:sub(position)
    return table.concat(parts), count
end

local function sed_address(script, i, extended)
    local digits = script:match("^%d+", i)
    if digits then
        return {line = tonumber(digits)}, i + #digits
    elseif script:sub(i, i) == "$" then
        return {final = true}, i + 1
    elseif script:sub(i, i) == "/" then
        local pattern, next_index = delimited(script, i + 1, "/")
        return {pattern = sed_pattern(pattern, extended)}, next_index
    end
    return nil, i
end

local function sed_substitute(script, i, item, extended)
    local delimiter = script:sub(i, i)
    if delimiter == "" or delimiter:match("[%s\\]") then
        fail("sed: 's' needs a delimiter such as /")
    end
    local pattern, replacement
    pattern, i = delimited(script, i + 1, delimiter)
    replacement, i = delimited(script, i, delimiter)
    item.pattern, item.replacement = sed_pattern(pattern, extended), sed_replacement(replacement)
    for _, part in ipairs(item.replacement) do
        if type(part) == "number" and part > item.pattern:groups() then
            fail("sed: invalid reference \\%d on 's' command's RHS", part)
        end
    end
    local flags = script:match("^[gp]*", i)
    item.global, item.print = flags:find("g", 1, true) ~= nil, flags:find("p", 1, true) ~= nil
    return i + #flags
end

-- Parse a script into commands {first?, last?, kind, ...}; addresses are line numbers, `$` or /pattern/.
local function parse_sed(script, extended)
    local list, i = {}, 1
    while true do
        i = script:find("[^%s;]", i)
        if not i then
            return list
        end
        local item = {}
        item.first, i = sed_address(script, i, extended)
        if item.first and script:sub(i, i) == "," then
            item.last, i = sed_address(script, i + 1, extended)
            if not item.last then
                fail("sed: missing address after ','")
            end
        end
        i = script:find("%S", i) or #script + 1
        item.kind = script:sub(i, i)
        if item.kind == "s" then
            i = sed_substitute(script, i + 1, item, extended)
        elseif item.kind == "p" or item.kind == "d" or item.kind == "q" then
            i = i + 1
        elseif item.kind == "" then
            fail("sed: missing command")
        else
            core.usage("sed: unsupported command '%s'; only s, p, d and q are supported", item.kind)
        end
        local rest = script:match("^[ \t]*(.?)", i)
        if rest ~= "" and rest ~= ";" and rest ~= "\n" then
            fail("sed: unexpected '%s' after '%s' command", rest, item.kind)
        end
        list[#list + 1] = item
    end
end

local function address_matches(address, number, text, final)
    if address.line then
        return number == address.line
    elseif address.final then
        return final
    end
    return address.pattern:find(text) ~= nil
end

-- A range starts on its first address and ends on its last; a line-number end at or before the start
-- line selects just that line.
local function selects(item, number, text, final)
    if not item.first then
        return true
    elseif not item.last then
        return address_matches(item.first, number, text, final)
    elseif item.active then
        local last = item.last
        item.active = not (last.line and number >= last.line or not last.line and address_matches(last, number, text, final))
        return true
    elseif address_matches(item.first, number, text, final) then
        item.active = not (item.last.line and item.last.line <= number or item.last.final and final)
        return true
    end
    return false
end

-- Without autoprint, line-number addresses bound the lines that can print, so reading can stop early.
local function last_needed_line(list, autoprint)
    local limit = 0
    for _, item in ipairs(list) do
        local address = item.last or item.first
        if autoprint or not address or not address.line or not item.first.line then
            return math.huge
        end
        limit = math.max(limit, address.line, item.first.line)
    end
    return limit
end

-- Run the script over the lines of list, writing to out. Lines are processed one behind the input so
-- `$` knows the final line.
local function run_sed(list, script, autoprint, out)
    for _, item in ipairs(script) do
        item.active = false
    end
    local limit, number, pending = last_needed_line(script, autoprint), 0, nil
    local function process(text, final)
        number = number + 1
        for _, item in ipairs(script) do
            if selects(item, number, text, final) then
                if item.kind == "d" then
                    return number >= limit
                elseif item.kind == "q" then
                    if autoprint then
                        out:line(text)
                    end
                    return true
                elseif item.kind == "p" then
                    out:line(text)
                else
                    local count
                    text, count = sed_gsub(item, text)
                    if count > 0 and item.print then
                        out:line(text)
                    end
                end
            end
        end
        if autoprint then
            out:line(text)
        end
        return number >= limit
    end
    for _, source in ipairs(list) do
        for line in core.lines("sed", source) do
            if pending ~= nil and process(pending, false) then
                return
            end
            pending = line
        end
    end
    if pending ~= nil then
        process(pending, true)
    end
end

-- Collects in-place output within the edit limit.
local function edit_buffer(label)
    local buffer = {parts = {}, size = 0}
    function buffer:write(text)
        self.size = self.size + #text
        if self.size > core.EDIT_MAX_BYTES then
            fail("sed: %s would exceed %d bytes", label, core.EDIT_MAX_BYTES)
        end
        self.parts[#self.parts + 1] = text
    end
    function buffer:line(text)
        self:write(text .. "\n")
    end
    return buffer
end

local function sed_in_place(ctx, operands, script, autoprint)
    if #operands == 0 then
        fail("sed: -i needs a file")
    end
    for _, operand in ipairs(operands) do
        local path = operand ~= "-" and core.resolve(ctx, operand) or fail("sed: -i needs a file, not '-'")
        local data = core.read_file("sed", path, core.EDIT_MAX_BYTES) or fail("sed: %s exceeds %d bytes", operand, core.EDIT_MAX_BYTES)
        local buffer = edit_buffer(operand)
        run_sed({{label = operand, text = data}}, script, autoprint, buffer)
        local result = table.concat(buffer.parts)
        if data ~= "" and data:sub(-1) ~= "\n" and result:sub(-1) == "\n" then
            result = result:sub(1, -2)
        end
        if result ~= data then
            core.replace_file(ctx, "sed", path, result)
        end
    end
end

command("sed", "sed [-n] [-i] [-E] [-e SCRIPT]... [SCRIPT] [FILE...]: commands [ADDR[,ADDR]]s/PATTERN/REPLACEMENT/[gp], "
    .. "p, d, q; ADDR is N, $ or /PATTERN/; POSIX basic regex, -E extended, -i edits files in place", function(ctx, args, input, out)
    local options, operands = parse("sed", args, "niEr", "e", "e")
    local text = options.e and table.concat(options.e, "\n") or table.remove(operands, 1) or fail("sed: missing script")
    local script = parse_sed(text, options.E or options.r)
    if #script == 0 then
        fail("sed: empty script")
    end
    if options.i then
        sed_in_place(ctx, operands, script, not options.n)
    else
        run_sed(core.sources(ctx, "sed", operands, input), script, not options.n, out)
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
