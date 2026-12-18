-- Standard library surface seen by file jobs and packaged Apps.
local function keys(t) local names = {} for name in pairs(t) do names[#names + 1] = name end table.sort(names) return table.concat(names, ',') end

-- Reviewed surface: a Lua upgrade adding a function that opens files or touches the process must fail here.
assert(keys(io) == 'close,flush,input,lines,open,output,popen,read,stderr,stdin,stdout,tmpfile,type,write')
assert(keys(os) == 'clock,date,difftime,execute,exit,getenv,remove,rename,setlocale,time,tmpname')
assert(keys(package) == 'config,cpath,loaded,loadlib,path,preload,searchers,searchpath' and #package.searchers == 2)
assert(keys(getmetatable(io.stdout).__index) == 'close,flush,lines,read,seek,setvbuf,write')
assert(keys(debug) == 'getinfo,traceback' and require('debug') == debug and require('io') == io and require('os') == os)

local dir = assert(debug.getinfo(1, 'S').source:match('^@(.*/)'))
assert(debug.getinfo(1).func == nil and not pcall(debug.getinfo, 1, 'f') and debug.getinfo(-1) == nil)
assert(loadfile(dir .. 'mod.lua')(2) == 3 and dofile(dir .. 'mod.lua') == 1 and select('#', dofile()) == 0)
assert(loadfile(dir .. 'env.lua', 't', {value = 7})() == 7 and not loadfile(dir .. 'mod.lua', 'b'))
local chunk, err = loadfile(dir .. 'bin.lua')
assert(not chunk and err:find('binary', 1, true))
assert(not load(string.dump(function() end)) and not load('return 1', nil, 'b') and load('return 1')() == 1)

assert(package.path:find(dir .. '?.lua', 1, true) == 1 and package.searchpath('mod', package.path) == dir .. 'mod.lua')
assert(require('helper') == 'helper' and require('pkg') == 'init')
assert(not package.searchpath('outside', args.root .. '/?.lua') and not package.loadlib('x', 'y'))

local denied, message, code = io.open(args.outside)
assert(not denied and message:find(args.outside, 1, true) and math.type(code) == 'integer')
assert(not loadfile(args.outside) and not pcall(dofile, args.outside) and not pcall(io.lines, args.outside))
assert(not io.open(args.system .. '/x.txt', 'w') and not pcall(io.open, dir .. 'mod.lua', 'q'))

local path = dir .. 'out.txt'
local file = assert(io.open(path, 'w'))
assert(file:setvbuf('full', 1 << 20) and not file:setvbuf('full', -1))
assert(file:write('a\n', 2, '\n') == file and file:close() and io.type(file) == 'closed file')
local count = 0
for _ in io.lines(path) do count = count + 1 end
assert(count == 2)
assert(io.output(path) and io.write('b') and io.close() and io.output(io.stdout) == io.stdout)
assert(io.input(path) and io.read('a') == 'b' and io.input(io.stdin) == io.stdin)
assert(io.read() == nil and io.read('a') == '' and not io.stdout:close())
assert(os.rename(path, dir .. 'moved.txt') and os.remove(dir .. 'moved.txt'))
assert(not os.remove(args.outside) and not os.rename(dir .. 'mod.lua', args.outside))
assert(os.execute() == false and select('#', os.execute('true')) == 3 and not pcall(io.popen, 'true') and not io.tmpfile())
local temp = os.tmpname()
assert(temp:sub(1, #args.root + 6) == args.root .. '/temp/' and assert(io.open(temp)):read('a') == '')
assert(assert(io.open(temp, 'w')):write('t'):close() and os.remove(temp))
assert(os.setlocale() == 'C' and os.setlocale('') == 'C' and not os.setlocale('fr_FR') and not pcall(os.setlocale, 'C', 'bad'))

-- Forgotten handles are collected when the open-file slots run out; held handles report EMFILE.
;(function() for _ = 1, 8 do assert(io.open(dir .. 'mod.lua')) end end)()
collectgarbage()
local held = {}
for i = 1, 4 do held[i] = assert(io.open(dir .. 'mod.lua')) end
local none, _, errno = io.open(dir .. 'mod.lua')
assert(not none and math.type(errno) == 'integer' and not pcall(io.lines, dir .. 'mod.lua'))
for _, handle in ipairs(held) do handle:close() end
assert(io.open(dir .. 'mod.lua')):close()

io.write('w')
print('p')
io.stderr:write('e\n')
return true
