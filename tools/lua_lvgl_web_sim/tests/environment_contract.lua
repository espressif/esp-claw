-- Upload as a script: the simulator must expose the firmware Lua language environment.
local function keys(t) local names = {} for name in pairs(t) do names[#names + 1] = name end table.sort(names) return table.concat(names, ',') end

assert(_VERSION == 'Lua 5.5' and math.maxinteger == 0x7fffffff and #string.pack('n', 0) == 4)
assert(type(require('json').decode('{"t":1794477196000}').t) == 'string')
assert(keys(debug) == 'getinfo,traceback' and not io.tmpfile() and not load(string.dump(function() end)))
assert(debug.getinfo(1, 'S').source:match('^@/uploads/scripts/') and #package.searchers == 2)

-- SYSTEM is read-only, DATA roots are writable and everything else is denied.
assert(not io.open('/sim/ipc.lua') and not io.open('/system/contract.txt', 'w'))
local file = assert(io.open('/storage/contract.txt', 'w'))
assert(file:write('ok') and file:close() and os.remove('/storage/contract.txt'))
local temp = os.tmpname()
assert(temp:find('^/ramfs/') and os.remove(temp))
local storage = require('storage')
assert(storage.get_root_dir() == '/storage' and not pcall(storage.listdir, '/sim'))

-- The job allocation budget matches PSRAM boards.
local ok, err = pcall(function() local held = {} for i = 1, 64 do held[i] = string.rep('x', 128 * 1024) .. i end end)
assert(not ok and tostring(err):find('not enough memory', 1, true))
collectgarbage()
print('ENVIRONMENT_CONTRACT_OK')
