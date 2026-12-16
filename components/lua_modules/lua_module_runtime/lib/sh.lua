-- Restricted shell-style commands over the standard io/os libraries and device modules.
local core = require("sh.core")
require("sh.files")
require("sh.text")
require("sh.system")
require("sh.net")

local M = {}

local fail, ShError, commands = core.fail, core.ShError, core.commands
-- Output keeps 1/N of the job's inline result limit as JSON escaping headroom, so it stays inline.
local INLINE_HEADROOM_DIVISOR = 8
local STATUS_FAILURE = core.STATUS_FAILURE
local STATUS_USAGE = core.STATUS_USAGE
local STATUS_NOT_FOUND = 127
local DEV_NULL = "/dev/null"
local UNSUPPORTED_KEYWORDS = {["for"] = true, ["while"] = true, ["until"] = true, ["if"] = true, ["case"] = true}

local Full = {}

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

core.command("help", "help [COMMAND]", function(_, args, _, out)
    local _, operands = core.parse("help", args)
    if operands[1] then
        local entry = commands[operands[1]] or fail("help: no command '%s'", operands[1])
        out:line("usage: " .. entry.usage)
        return
    end
    for _, name in ipairs(core.order) do
        out:line(commands[name].usage)
    end
    out:line("Join commands with |, ;, && or ||; redirect with >, >>, <, 2> or 2>&1. No shell loops (for/while/if) or $var expansion. Relative paths start at pwd.")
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

-- Expand unquoted * and ? in the last path component; trailing "/" restricts matches to directories.
local function expand(ctx, words)
    local argv = {}
    for _, word in ipairs(words) do
        local target = word.text:sub(-1) == "/" and word.text:match("^(.-)/*$") or word.text
        local dirs_only = target ~= "" and target ~= word.text
        local dir, name = target:match("^(.*/)([^/]*)$")
        dir, name = dir or "", name or target
        local before = #argv
        if word.glob and not dir:find("[*?]") and name:find("[*?]") then
            local path = core.resolve(ctx, dir == "" and "." or dir)
            local entry = ctx.storage.stat(path)
            for _, child in ipairs(entry and entry.type == "dir" and core.listdir(ctx, "sh", path) or {}) do
                if (not dirs_only or child.type == "dir") and child.name:find(core.glob_pattern(name)) and (child.name:sub(1, 1) ~= "." or name:sub(1, 1) == ".") then
                    argv[#argv + 1] = dir .. child.name .. (dirs_only and "/" or "")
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
local function checked(fn, root)
    return function(path, ...)
        local ok, result, detail = pcall(fn, path, ...)
        if not ok then
            if path == "/" and root then
                fail("cannot access '/': %s (use %s or /system instead)", tostring(result), root)
            end
            fail("cannot access '%s': %s", tostring(path), tostring(result))
        end
        return result, detail
    end
end

local function new_context(options)
    local storage = core.need("storage", "sh")
    local root = storage.get_root_dir()
    local cwd = options.cwd or root
    if type(cwd) ~= "string" or cwd:sub(1, 1) ~= "/" then
        fail("sh: cwd must be an absolute path")
    end
    local guarded = setmetatable({stat = checked(storage.stat, root), remove_tree = checked(storage.remove_tree, root)}, {__index = storage})
    return {storage = guarded, cwd = core.normalize(cwd)}
end

-- Apply redirections in order to streams {stdout, stderr}; return the redirected stdin text, if any.
local function redirect(ctx, redirects, streams, files)
    local input
    for _, item in ipairs(redirects) do
        if item.dup then
            streams[item.fd] = streams[item.dup]
        elseif item.fd == 0 then
            input = item.path == DEV_NULL and "" or core.read_file("sh", core.resolve(ctx, item.path), core.PIPE_MAX_BYTES) or
                fail("sh: %s exceeds %d bytes", item.path, core.PIPE_MAX_BYTES)
        elseif item.path == DEV_NULL then
            streams[item.fd] = NullSink
        else
            local file = core.open_file("sh", core.resolve(ctx, item.path), item.mode)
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
            if UNSUPPORTED_KEYWORDS[name] then
                core.abort(STATUS_USAGE, "sh: '%s' loops/conditionals are not supported; pass globs directly to commands or use lua_exec", name)
            end
            core.abort(STATUS_NOT_FOUND, "sh: %s: command not found (run 'help')", name)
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
            status, message = STATUS_FAILURE, string.format("sh: output of '%s' exceeds %d bytes; filter it earlier", name, core.PIPE_MAX_BYTES)
        elseif getmetatable(status) == ShError and not status.status then
            status, message = STATUS_FAILURE, status.message
        else
            -- Job terminations, bugs and aborts end the whole command line.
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
        local out = index == #pipeline and ctx.stdout or sink(core.PIPE_MAX_BYTES, true)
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
        status = status.status or STATUS_USAGE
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
    local ok, value = pcall(fn, ...)
    if ok then
        return value
    elseif getmetatable(value) == ShError then
        return nil, {code = "command_failed", message = value.message}
    end
    error(value, 0)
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
        local target = core.resolve(ctx, path)
        local data = core.read_file("edit", target, core.EDIT_MAX_BYTES) or fail("edit: %s exceeds %d bytes", path, core.EDIT_MAX_BYTES)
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
        local text = table.concat(parts)
        core.replace_file(ctx, "edit", target, text)
        return {replacements = count, bytes = #text}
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
    -- Fail at the lookup: calling the nil it would return only reports "attempt to call a nil value".
    error(string.format("sh has no command or function '%s'; sh.run('help') lists commands, and file APIs such as "
        .. "exists and stat are in the storage module", tostring(name)), 2)
end})
