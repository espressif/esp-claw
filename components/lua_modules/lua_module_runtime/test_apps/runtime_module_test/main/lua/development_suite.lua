local runtime = require("runtime")
local test = require("agent_test")
local sh = require("sh")
local storage = require("storage")

-- Context table mutations must not leak into subsequent runtime.context() reads.
local ctx = runtime.context()
assert(ctx.script_path == storage.join_path(storage.get_root_dir(), "lua", "development_suite.lua"))
assert(ctx.source == "service")
ctx.source = "model"
assert(runtime.context().source == "service")

assert(runtime.check({ code = "error('must never execute')" }).valid)
local valid, err = runtime.check({ code = "local a =\nreturn" })
assert(valid == nil and err.code == "syntax_error" and err.line == 2)
valid, err = runtime.check({ path = "/etc/passwd" })
assert(valid == nil and err.code == "path_denied")
assert(not pcall(runtime.check, { code = "return 1", path = "/system/x" }))
assert(runtime.check({ path = runtime.context().script_path }).valid)

do
    local pair <close> = assert(runtime.regex("([a-z]+)=(\\d+)?"))
    local first, last, key, value = pair:find("x key= y")
    assert(first == 3 and last == 6 and key == "key" and value == false and pair:groups() == 2)
    assert(select(4, pair:find("k=12", 1)) == "12" and pair:find("k=1", 4) == nil)
    assert(runtime.regex("^b"):find("ab", 2) == nil and runtime.regex("b"):find("a\0b") == 3)
    assert(runtime.regex("A", { icase = true }):find("xa") == 2 and runtime.regex("a+", { basic = true }):find("aa+") == 2)
    local _, _, word, digit = runtime.regex("\\b(\\w+)\\b=\\b(\\d)"):find("x key=1")
    assert(word == "key" and digit == "1" and runtime.regex("\\b(a)\\b"):groups() == 1)
    assert(runtime.regex(""):find("abc", 2) == 2 and runtime.regex("[\\d.]+"):find("v1.2") == 2)
    local bad, regex_err = runtime.regex("a{300}")
    assert(bad == nil and regex_err.code == "invalid_pattern" and regex_err.message:find("interval", 1, true))
    assert(not pcall(runtime.regex, "a", { extended = true }))
    assert(getmetatable(pair) == false)
    pair:close()
    pair:close()
    assert(not pcall(pair.find, pair, "a=1"))
end

do
    local held = {}
    for i = 1, 16 do held[i] = assert(runtime.regex("a")) end
    local extra, limit = runtime.regex("b")
    assert(not extra and limit.code == "resource_limit")
    held[1]:close()
    held[1] = assert(runtime.regex("b"))
    for i = 1, 64 do
        held[1] = nil
        held[1] = assert(runtime.regex("c"))
    end
    for _, re in ipairs(held) do re:close() end
    local pattern = "(" .. string.rep("x", 12) .. "){255}"
    local large = assert(runtime.regex(pattern))
    local extra_large, err = runtime.regex(pattern)
    assert(not extra_large and err.code == "resource_limit")
    large:close()
    assert(runtime.regex(pattern)):close()
end

local report = test.run {
    code = "return args.a + require('sensor').read()",
    schema = { a = { type = "number", required = true, integer = true, min = 0 } },
    modules = { sensor = { read = function() return 3 end } },
    cases = {
        { name = "sum", args = { a = 2 }, expected = 5 },
        { name = "zero", args = { a = 0 }, expected = 3 },
        { name = "invalid", args = { a = -1 }, expected = 2 },
        { name = "mismatch", args = { a = 1 }, expected = 0 },
    },
}
assert(report.passed == 2 and report.failed == 2)
assert(report.cases[3].error:find("parameter minimum", 1, true))
report = test.run { code = "return require('storage').exists('/bad')", cases = { { expected = true } } }
assert(report.failed == 1 and report.cases[1].error:find("explicit double", 1, true))
report = test.run {
    code = "args.value.x=2; return args.value",
    cases = {
        { args = { value = { x = 1 } }, expected = { x = 2 } },
        { args = { value = { x = 0 } }, verify = function(value) assert(value.x == 2) end },
    },
}
assert(report.passed == 2)
assert(test.validate({ n = 2 }, { n = { type = "number", integer = true } }).valid)
valid, err = test.validate({}, { n = { required = true } })
assert(valid == nil and err.code == "invalid_args")

local resources = assert(runtime.resources())
local screen = assert(runtime.resources("device:test-screen"))[1]
assert(screen.policy == "exclusive" and screen.users == 1 and not screen.available)
assert(screen.owner == "lua/job/1111111111111111" and screen.job_id == "1111111111111111")
local bus = assert(runtime.resources("device:test-bus"))[1]
assert(bus.policy == "shared" and bus.available)
local unknown, unknown_error = runtime.resources("device:missing")
assert(unknown == nil and unknown_error.code == "not_found")
assert(not pcall(test.run, { code = "return true", cases = { unexpected = { expected = true } } }))

-- Custom Lua modules and .md documentation sidecars under package.path must be discovered, while dotted names are ignored.
-- Built-in library docs live in the builtin_lua_modules skill instead of beside the library.
local mod_root = storage.join_path(storage.get_root_dir(), "lua")
local builtin_root = storage.join_path(storage.get_root_dir(), "scripts/builtin/lib/pkg")
local builtin_doc_root = storage.join_path(storage.get_root_dir(), "skills/builtin_lua_modules/scripts/builtin/lib/pkg")
assert(storage.mkdir(builtin_root) and storage.mkdir(builtin_doc_root))
do
    local f <close> = assert(io.open(storage.join_path(builtin_root, "helper.lua"), "wb"))
    assert(f:write("return true"))
end
do
    local f <close> = assert(io.open(storage.join_path(builtin_doc_root, "helper.md"), "wb"))
    assert(f:write("Built-in library documentation"))
end
do
    local f <close> = assert(io.open(storage.join_path(mod_root, "discoverable.lua"), "wb"))
    assert(f:write("return {value=42}"))
end
do
    local f <close> = assert(io.open(storage.join_path(mod_root, "discoverable.md"), "wb"))
    assert(f:write("Library test documentation"))
end
do
    local f <close> = assert(io.open(storage.join_path(mod_root, "not.importable.lua"), "wb"))
    assert(f:write("return false"))
end
local found = {}
for _, module in ipairs(runtime.modules()) do
    assert(not found[module.name])
    found[module.name] = true
    assert(module.name ~= "not.importable")
    if module.name == "discoverable" then
        assert(module.documentation == storage.join_path(mod_root, "discoverable.md"))
    elseif module.name == "pkg.helper" then
        assert(module.documentation == storage.join_path(builtin_doc_root, "helper.md"))
    end
end
assert(found.runtime and found.storage and found.discoverable and found["pkg.helper"])
assert(require("discoverable").value == 42)
os.remove(storage.join_path(mod_root, "discoverable.lua"))
os.remove(storage.join_path(mod_root, "discoverable.md"))
os.remove(storage.join_path(mod_root, "not.importable.lua"))
assert(sh.run("rm -r " .. storage.join_path(storage.get_root_dir(), "scripts") .. " " ..
              storage.join_path(storage.get_root_dir(), "skills")) == "")

local root = storage.join_path(storage.get_root_dir(), "sh_test")
local function run(command)
    local output, failure = sh.run(command, { cwd = root })
    return output or error(command .. ": " .. failure.message)
end
assert(sh.run("mkdir -p sh_test/a/b") == "")
assert(run("pwd") == root .. "\n")
assert(storage.mkdir(root .. "/deep/x/y") and storage.mkdir(root .. "/deep/x/y") and storage.stat(root .. "/deep/x/y").type == "dir")
assert(not sh.run("mkdir none/child", { cwd = root }) and run("mkdir -p none/child") == "" and run("rm -r deep none") == "")
do
    local file <close> = assert(io.open(root .. "/notes.txt", "wb"))
    assert(file:write("beta 2\nalpha 10\nbeta 2\ngamma 1\n"))
end
for _, path in ipairs({ root .. "/notes.txt", root .. "/notes.txt/child" }) do
    local mk, mk_err = storage.mkdir(path)
    assert(not mk and tostring(mk_err):find("Not a directory", 1, true), path)
end
local ls_r = run("ls -R a")
assert(ls_r:find("a:\nb/\n", 1, true) and ls_r:find("\na/b:\n", 1, true) and run("ls -R -l ."):find("%./a:\n"))
assert(run("cat -n notes.txt | head -n 1") == "     1\tbeta 2\n")
assert(run("sort -n -k 2 notes.txt | head -1") == "gamma 1\n")
assert(run("sort notes.txt | uniq -c | sort -rn | head -n 1") == "      2 beta 2\n")
assert(run("grep -n -i ALPHA notes.txt") == "2:alpha 10\n" and run("grep -c beta notes.txt") == "2\n")
assert(run("grep '[0-9][0-9]' notes.txt") == "alpha 10\n" and run("grep -v -F 'a 1' notes.txt | wc -l") == "      2\n")
assert(run("cut -d ' ' -f 2 notes.txt | sort -n | tail -n 1") == "10\n" and run("wc -l notes.txt") == "      4 notes.txt\n")
assert(run("sed -n 2,3p notes.txt") == "alpha 10\nbeta 2\n" and run("tail -n +4 notes.txt") == "gamma 1\n")
assert(run("grep -E 'alpha|gamma' notes.txt") == "alpha 10\ngamma 1\n" and run("grep -c -e alpha -e gamma notes.txt") == "2\n")
assert(run("grep -o '[0-9]\\+' notes.txt | sort -n | tail -n 1") == "10\n" and run("grep -w -c beta notes.txt") == "2\n")
assert(not sh.run("grep -w bet notes.txt", { cwd = root }) and run("grep -q beta notes.txt && grep -H -c beta notes.txt") == "notes.txt:2\n")
assert(run("grep -n -A 1 alpha notes.txt") == "2:alpha 10\n3-beta 2\n" and run("grep -C 1 gamma notes.txt") == "beta 2\ngamma 1\n")
assert(run("echo 'a\nx\nx\nx\na' > context.txt && grep -A 1 a context.txt && rm context.txt") == "a\nx\n--\na\n")
assert(run("sed 's/beta/B/' notes.txt | head -n 1") == "B 2\n" and run("sed -n '/alpha/p;$p' notes.txt") == "alpha 10\ngamma 1\n")
assert(run("sed '2d;$d' notes.txt") == "beta 2\nbeta 2\n" and run("sed 2q notes.txt") == "beta 2\nalpha 10\n")
assert(run("sed -n -e 1p -e '4p' notes.txt") == "beta 2\ngamma 1\n")
assert(run("sed -E 's/([a-z]+) ([0-9]+)/\\2=\\1/g' notes.txt | head -n 2") == "2=beta\n10=alpha\n" and run("sed -n 3,1p notes.txt") == "beta 2\n")
assert(run("sed 's/\\([a-z]*\\) \\(.*\\)/\\2-\\1/' notes.txt | head -n 1") == "2-beta\n")
assert(run("grep -E '^(alpha|gamma) [0-9]{1,2}$' notes.txt") == "alpha 10\ngamma 1\n" and run("grep -c 'alpha\\|gamma' notes.txt") == "2\n")
assert(run("grep -c -E '\\bbeta\\b' notes.txt") == "2\n" and not sh.run("grep -E '\\bbet\\b' notes.txt", { cwd = root }))
assert(run("grep -o -P '\\w+' notes.txt | head -n 2") == "beta\n2\n" and run("grep -i 'ALPHA [[:digit:]]' notes.txt") == "alpha 10\n")
assert(not sh.run("grep 'a+' notes.txt", { cwd = root }) and run("grep -c -E 'a+' notes.txt") == "4\n")
assert(run("echo 'abc def' | grep -o '\\<[a-z]'") == "a\nd\n" and run("echo 'a-b c' | grep -o -E '[\\w-]+'") == "a-b\nc\n")
assert(run("echo a-b | sed -E 's/\\b-/X/'") == "aXb\n" and not sh.run("echo 'x -y' | grep -E '\\b-'", { cwd = root }))
assert(run("echo abc | sed 's/b*/X/g'") == "XaXcX\n" and run("echo a.b.c | sed 's/\\./-/g'") == "a-b-c\n")
assert(run("echo b | sed -E 's/(x)|(b)/[\\1\\2]/'") == "[b]\n" and run("echo ab | sed -E 's/a|b/<&>/g'") == "<a><b>\n")
for command, message in pairs({
    ["grep '\\(a\\)\\1' notes.txt"] = "back-references",
    ["grep -E 'a*?' notes.txt"] = "lazy",
    ["grep -E '(?:a)' notes.txt"] = "Perl syntax",
    ["grep -E '(a{16}){17}' notes.txt"] = "too large",
    ["grep -E '\\x41' notes.txt"] = "not supported",
    ["sed 's/a/\\2/' notes.txt"] = "invalid reference",
}) do
    local output, failure = sh.run(command, { cwd = root })
    assert(output == nil and failure.message:find(message, 1, true), command)
end
assert(run("sed -n '/alpha/,/gamma/p' notes.txt") == "alpha 10\nbeta 2\ngamma 1\n" and run("sed -e 's|a|[&]|' notes.txt | head -1") == "bet[a] 2\n")
assert(run("cp notes.txt sed.txt && sed -i 's/gamma/omega/' sed.txt && tail -n 1 sed.txt && rm sed.txt") == "omega 1\n")
assert(run("hexdump -C -n 4 notes.txt"):find("^00000000  62 65 74 61 .*|beta|\n00000004\n$"))
assert(run("cp notes.txt a/b") == "" and run("ls a/b") == "notes.txt\n" and run("ls *.txt") == "notes.txt\n")
assert(run("mv a/b/notes.txt a/copy.txt") == "" and run("ls a") == "b/\ncopy.txt\n")
assert(run("echo */") == "a/\n" and run("echo a/*/") == "a/b/\n" and run("ls a/*/") == "")
assert(run("find . -type f -name '*.txt'") == root .. "/a/copy.txt\n" .. root .. "/notes.txt\n")
assert(run("grep -r -l gamma a") == root .. "/a/copy.txt\n" and run("cp notes.txt notes.txt.edit-new") == "")
assert(sh.edit(root .. "/notes.txt", "alpha", "delta").replacements == 1 and sh.grep("-c", "delta", root .. "/notes.txt") == "1\n")
local output, failure = sh.edit(root .. "/notes.txt", "beta", "x")
assert(output == nil and failure.message:find("2 times", 1, true) and run("ls") == "a/\nnotes.txt\n")
assert(sh.run("date +%Y") == os.date("%Y") .. "\n" and sh.run("date +%%s") == "%s\n" and sh.run("uptime"):find("^up "))
do
    local space = storage.get_free_space()
    local total = tonumber(space.total) or 0
    local used = tonumber(space.used) or 0
    local function kblocks(value)
        local n = tonumber(value) or 0
        return math.type(n) == "integer" and tostring(n // 1024) or string.format("%.0f", math.floor(n / 1024))
    end
    local expected_use = string.format("%.0f%%", total > 0 and (used / total * 100) or 0)
    local df_out = assert(run("df"))
    assert(df_out:find("Filesystem%s+1K%-blocks%s+Used%s+Available%s+Use%%%s+Mounted on"))
    assert(df_out:find("\ndata%s+" .. kblocks(space.total) .. "%s+" .. kblocks(space.used) .. "%s+" .. kblocks(space.free)
        .. "%s+" .. expected_use:gsub("%%", "%%%%") .. "%s+" .. storage.get_root_dir():gsub("[%-%.%+%[%]%(%)%$%^%%%?%*]", "%%%1") .. "\n?$"))
    local dfh_out = assert(run("df -h"))
    assert(dfh_out:find("Filesystem%s+Size%s+Used%s+Avail%s+Use%%%s+Mounted on"))
    assert(dfh_out:find("\ndata%s+%S+[BKMGT]%s+%S+[BKMGT]%s+%S+[BKMGT]%s+" .. expected_use:gsub("%%", "%%%%")
        .. "%s+" .. storage.get_root_dir():gsub("[%-%.%+%[%]%(%)%$%^%%%?%*]", "%%%1") .. "\n?$"))
end
assert(run("du a") == "0\ta/b\n31\ta\n" and run("du -s a") == "31\ta\n" and run("du -sh notes.txt") == "31B\tnotes.txt\n")
assert(run("echo '2K\n512B\n1.5M\n1024B' | sort -h") == "512B\n1024B\n2K\n1.5M\n" and run("echo '2K\n512B\n1.5M\n1024B' | sort -rh") == "1.5M\n2K\n1024B\n512B\n")
assert(run("du -sh a notes.txt | sort -h") == "31B\ta\n31B\tnotes.txt\n")
assert(sh.run("ls --help"):find("^usage: ls") and sh.run("help"):find("grep"))
local free_out = assert(sh.run("free"))
assert(free_out:find("total +used +free +min_free +largest"))
if require("system").memory().internal then
assert(free_out:find("\ninternal +%S+ +%S+ +%S+ "))
end
assert(sh.run("tasks -s name -n 1"):find("^NAME.-\n%S+ ") and sh.run("ps -s name -n 1"):find("^NAME") and sh.run("top --help"):find("^usage: top"))
local firmware = require("system").info().firmware
assert(sh.run("uname") == firmware.app_name .. "\n" and sh.run("uname -a"):find(firmware.version, 1, true))
assert(sh.run("reboot -d 86400") == "restart scheduled in 86400000 ms\n" and require("system").cancel_restart())

local inline = runtime.context().max_inline_result_bytes
local limit = inline - inline // 8
-- The cut falls inside a multi-byte character, which must stay whole on the continuation side.
local big = string.rep("x", limit - 1) .. "错\n" .. string.rep("tail\n", 20)
do
    local file <close> = assert(io.open(root .. "/big.txt", "wb"))
    assert(file:write(big))
end
local truncated = sh.run("cat big.txt missing || touch cut.txt", { cwd = root })
local kept, start = truncated:match("output truncated at (%d+) of %d+ bytes; append '| tail %-c %+(%d+)'")
assert(tonumber(kept) == limit - 1 and tonumber(start) == limit and truncated:sub(1, limit) == big:sub(1, limit - 1) .. "\n")
assert(utf8.len(truncated) and storage.exists(root .. "/cut.txt") and run("cat big.txt | tail -c +" .. start) == big:sub(limit))
assert(not pcall(sh.run, "true", { max_bytes = 1 }) and not sh.run("tail -c 5 big.txt", { cwd = root }))
for command, message in pairs({
    ["ls missing"] = "missing", ["ls -Z"] = "unsupported option -Z", ["du -Z"] = "unsupported option -Z",
    ["ls /"] = "or /system instead", ["sleep 1 &"] = "unsupported operator",
    ["for f in *; do echo x; done"] = "loops/conditionals are not supported",
    ["if true; then echo x; fi"] = "loops/conditionals are not supported",
    ["nope"] = "command not found", ["ping host"] = "'net' module", ["cat /etc/passwd"] = "passwd", ["cat 'x"] = "unterminated",
    ["cat $HOME"] = "unquoted '$'", ["grep -m 0 a notes.txt"] = "invalid value", ["mv notes.txt a/copy.txt"] = "exists",
    ["tasks -i 10"] = "run time statistics", ["cp notes.txt NOTES.TXT"] = "same file", ["ls /etc"] = "cannot access '/etc'",
    ["echo a |"] = "missing command after '|'", ["true && ; echo"] = "missing command", ["cat a"] = "Is a directory",
    ["cat < missing"] = "missing", ["ls 2>&10"] = "unsupported operator", ["ls 2>&1x"] = "unsupported operator",
    ["ls 10> x"] = "unsupported operator", ["cd a b"] = "too many",
    ["sed 'y/a/b/' notes.txt"] = "unsupported command", ["grep 'a\\{2' notes.txt"] = "no valid interval",
    ["sed -i 's/a/b/'"] = "-i needs a file", ["sed 's/a/b' notes.txt"] = "unterminated", ["reboot -d x"] = "invalid delay",
    ["nc -z host 80"] = "'net' module", ["nc host 80"] = "only port probes", ["curl http://host/"] = "'http' module",
    ["curl --silent"] = "expected one URL", ["curl --bogus x"] = "unsupported option --bogus", ["wget http://host/"] = "'http' module",
    ["grep -E 'zz(' notes.txt"] = "'(' has no matching ')'", ["grep 'zz\\)' notes.txt"] = "')' has no matching '('",
    ["grep 'zz[a' notes.txt"] = "no closing ']'", ["grep 'zz\\' notes.txt"] = "ends with a backslash",
    ["sed -E 's/zz(/b/' notes.txt"] = "'(' has no matching ')'",
}) do
    output, failure = sh.run(command, { cwd = root })
    assert(output == nil and failure.code == "command_failed" and failure.message:find(message, 1, true), command)
end
assert(run("echo one > out.txt; echo -n two >> out.txt && cat out.txt") == "one\ntwo")
assert(run("false || echo fallback; false && echo skipped; true && echo done # comment") == "fallback\ndone\n")
assert(run("cat < notes.txt | wc -l") == "      4\n" and run("ls missing 2> /dev/null || echo gone") == "gone\n")
assert(run("ls missing > out.txt 2>&1; grep -c missing out.txt") == "1\n" and run("ls missing 2> out.txt; cat out.txt"):find("^ls: cannot access 'missing'"))
assert(run("cd a && pwd; touch t.txt && [ -f t.txt ] && test ! -s t.txt && echo empty") == root .. "/a\nempty\n")
assert(run("ls missing 2>&1 > out.txt; wc -c out.txt"):find("^ls: cannot access 'missing'.*\n +0 out.txt\n$"))
assert(run("echo a \\\n b\n\n# comment\necho c 1> out.txt; cat out.txt") == "a b\nc\n")
local stdout, stderr, status = sh.execute("echo hi; echo oops >&2; ls missing; grep zzz notes.txt", { cwd = root })
assert(stdout == "hi\n" and stderr:find("^oops\nls: cannot access 'missing'") and status == 1)
stdout, stderr, status = sh.execute("cat big.txt", { cwd = root })
assert(#stdout == limit - 1 and stderr:find("output truncated", 1, true) and status == 1)
assert(select(3, sh.execute("nope", { cwd = root })) == 127 and select(3, sh.execute("echo 'x", { cwd = root })) == 2)
-- Unsupported features stop the whole line and survive 2>/dev/null, so hidden stderr never reads as empty output.
output, failure = sh.run("echo before; find . -printf x 2>/dev/null; echo after", { cwd = root })
assert(output == nil and failure.status == 2 and failure.message:find("find: unsupported '-printf'", 1, true))
assert(failure.output:find("^before\n") and not failure.output:find("after", 1, true))
stdout, stderr, status = sh.execute("ls -Z 2>/dev/null | sort; nope 2>/dev/null || echo fallback", { cwd = root })
assert(stdout == "" and stderr:find("ls: unsupported option -Z", 1, true) and status == 2)
stdout, stderr, status = sh.execute("nope 2>/dev/null || echo fallback", { cwd = root })
assert(stdout == "" and stderr:find("nope: command not found", 1, true) and status == 127)
local hidden = assert(io.popen("sort -Z sh_test/notes.txt 2>/dev/null"))
assert(hidden:read("a") == "" and select(3, hidden:close()) == 2)
local listed = run("find . -type f | sort")
assert(listed:find("notes.txt", 1, true) and run("find . -type f -print 2>/dev/null | sort") == listed)
for command, message in pairs({
    ["find . -type f -print0 2>/dev/null | sort"] = "find: unsupported '-print0'",
    ["find . -maxdepth 2>/dev/null | sort"] = "find: missing argument to '-maxdepth'",
    ["head -n x notes.txt 2>/dev/null | sort"] = "head: invalid value 'x' for -n",
    ["grep -e 2>/dev/null | sort"] = "grep: option -e requires a value",
}) do
    stdout, stderr, status = sh.execute(command, { cwd = root })
    assert(stdout == "" and stderr:find(message, 1, true) and status == 2, command)
end
assert(select(2, pcall(function() return sh.exists(root) end)):find("sh has no command or function 'exists'", 1, true))
assert(run("grep -c '%b()' notes.txt || true") == "0\n" and run("grep -c '[%]]' notes.txt || true") == "0\n")
output, failure = sh.run("grep zzz notes.txt", { cwd = root })
assert(output == nil and failure.status == 1 and failure.message == "exit status 1" and failure.output == "")
local ok, kind, code = os.execute("cd sh_test && echo hi > exec.txt")
assert(os.execute() == true and ok == true and kind == "exit" and code == 0)
ok, kind, code = os.execute("nope")
assert(ok == nil and kind == "exit" and code == 127)
local pipe = assert(io.popen("cat sh_test/exec.txt; false"))
assert(pipe:read("l") == "hi" and pipe:read("a") == "" and select(3, pipe:close()) == 1 and io.type(pipe) == "closed file")
assert(select(3, assert(io.popen("true")):close()) == 0 and not io.popen("cat", "w") and not pcall(io.popen, "true", "rw"))
assert(run("rm cut.txt exec.txt out.txt") == "" and run("rm -r a") == "" and not storage.exists(root .. "/a") and sh.run("rm -r sh_test") == "")
return { passed = true }
