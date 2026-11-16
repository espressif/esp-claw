local s = require('storage')
local root = s.get_root_dir()
assert(s.read_file(root .. '/recover.txt') == 'updated')
assert(s.read_lines(root .. '/recover.txt').lines[1].text == 'updated')
local pending=assert(s.grep_files(root..'/pending',{query='updated'}))
assert(not pending.complete and pending.reason=='recovery_required' and pending.blocked_path==root..'/pending/file.lua')
assert(s.read_lines(pending.blocked_path).lines[1].text=='updated')
assert(s.grep_files(root..'/pending',{query='updated'}).complete)
assert(s.read_file(root .. '/orphan.txt') == 'original')
assert(s.read_file(root .. '/rollback.txt') == 'original')
assert(s.read_file(root .. '/committed.txt') == 'updated')
for _, name in ipairs({'ambiguous','malformed','linked'}) do
    local r,e=s.read_lines(root..'/'..name..'.txt')
    assert(r==nil and e.code=='recovery_conflict')
end
for _, entry in ipairs(s.listdir(root)) do assert(not entry.name:find('claw%-edit')) end
assert(not pcall(s.read_lines,root .. '/link.lua'))
assert(not pcall(s.read_file,root .. '/linked.txt'))
print('PASS: recovery after runtime restart; reserved sidecars hidden; symlink denied')
return true
