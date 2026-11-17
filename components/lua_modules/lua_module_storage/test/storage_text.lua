local s = require('storage')
local json = require('json')
local root = s.join_path(s.get_root_dir(), 'storage_text_test')
assert(not s.exists(root), 'test directory exists; inspect before retrying')
assert(s.mkdir(root))
local path = root .. '/code.lua'
local function write(text) assert(s.write_file(path, text)); return assert(s.read_lines(path)).version end
local function failure(code, fn, ...)
    local result, err = fn(...)
    assert(result == nil and err.code == code, (err and err.code) or 'unexpected success')
end
local version = write('first\r\n\n搜索😀\nlast')
local page = assert(s.read_lines(path, {start_line=2, max_lines=2}))
assert(#page.lines == 2 and page.lines[1].line == 2 and page.lines[1].text == '')
assert(page.lines[2].text == '搜索😀' and page.lines[2].column == 1 and not page.eof)
page = assert(s.read_lines(path, {cursor=json.decode(json.encode(page.next_cursor))}))
assert(page.eof and page.lines[1].line == 4 and page.lines[1].text == 'last')
assert(s.read_lines(path, {start_line=99}).eof)
assert(not pcall(s.read_lines, path, {cursor=page.next_cursor, max_lines=0}))
local old = assert(s.read_lines(path, {max_lines=1})).next_cursor
write('x')
failure('version_conflict', s.read_lines, path, {cursor=old})
write('replacement')
failure('version_conflict', s.read_lines, path, {cursor=old})
version = write('')
page = assert(s.read_lines(path)); assert(page.eof and #page.lines == 0)
write('a\n'); page = assert(s.read_lines(path)); assert(page.eof and #page.lines == 1)
write('a\r\r\n'); page = assert(s.read_lines(path)); assert(page.lines[1].text == 'a\r')
local long = string.rep('😀', 1500) .. '\r\nlast'
write(long)
local cursor, pieces, calls = nil, {}, 0
repeat
    page = assert(s.read_lines(path, {cursor=cursor, max_bytes=1024, max_lines=3}))
    assert(#json.encode(page) <= 1024)
    for _, line in ipairs(page.lines) do
        assert(utf8.len(line.text))
        if line.line == 1 then pieces[#pieces+1] = line.text end
    end
    calls = calls + 1; assert(calls < 200)
    cursor = page.next_cursor
until page.eof
assert(table.concat(pieces) == string.rep('😀', 1500))
assert(s.write_file(path,'nul\0text')); failure('not_text', s.read_lines, path)
assert(s.write_file(path,'\255')); failure('not_text', s.read_lines, path)
write(string.rep('a', 4095) .. '😀\n'); assert(s.read_lines(path).version)

version = write('old\r\nold\nlast')
local spec = {expected_version=version, edits={{old_text='old',new_text='新',expected_matches=2}},dry_run=true}
local preview = assert(s.edit_file(path, spec))
assert(preview.dry_run and not preview.applied and preview.matches[1] == 2 and s.read_lines(path).version == version)
spec.dry_run = false
local edited = assert(s.edit_file(path, spec))
assert(edited.applied and edited.version == preview.version and s.read_file(path) == '新\r\n新\nlast')
failure('version_conflict', s.edit_file, path, spec)
version = write('old old')
failure('match_count', s.edit_file, path, {expected_version=version,edits={{old_text='old',new_text='x'}}})
failure('match_count', s.edit_file, path, {expected_version=version,edits={{old_text='missing',new_text='x'}}})
assert(s.read_file(path) == 'old old')
version = write('aaa')
failure('overlapping_edits', s.edit_file, path, {expected_version=version,edits={{old_text='aa',new_text='x'}}})
version = write('abc')
failure('overlapping_edits', s.edit_file, path, {expected_version=version,edits={{old_text='ab',new_text='x'},{old_text='bc',new_text='y'}}})
version = write('abc abc')
assert(s.edit_file(path, {expected_version=version,edits={{old_text='abc',new_text='def',expected_matches=2},{old_text='bc ',new_text='x'}}}) == nil)
assert(s.read_file(path) == 'abc abc')
version = write('abc xyz')
assert(s.edit_file(path, {expected_version=version,edits={{old_text='abc',new_text='xyz'},{old_text='xyz',new_text='abc'}}}))
assert(s.read_file(path) == 'xyz abc') -- replacements never feed later edits
version = write(string.rep('q', 4094) .. 'old' .. string.rep('z', 4000))
assert(s.edit_file(path, {expected_version=version,edits={{old_text='old',new_text='changed'}}}))
assert(s.read_file(path) == string.rep('q',4094)..'changed'..string.rep('z',4000))

-- Options can have metatables: borrowed fragments stay rooted, and same-job
-- callbacks can reenter storage while the instance lock excludes other jobs.
version = write(string.rep('o',200)..string.rep('x',200))
local function generated(old,new)
    return setmetatable({}, {__index=function(_,key)
        collectgarbage('collect')
        if key=='old_text' then assert(s.read_file(path)); return string.rep(old,200) end
        if key=='new_text' then return string.rep(new,200) end
        if key=='expected_matches' then return 1 end
    end})
end
assert(s.edit_file(path,{expected_version=version,edits={generated('o','n'),generated('x','y')}}))
assert(s.read_file(path)==string.rep('n',200)..string.rep('y',200))
local fragments, edits = {}, {}
for i=1,16 do
    fragments[i]=string.format('[%02d]',i)
    edits[i]={old_text=fragments[i],new_text='done'}
end
version=write(table.concat(fragments,' '))
assert(s.edit_file(path,{expected_version=version,edits=edits}))
assert(s.read_file(path)==string.rep('done ',15)..'done')

assert(s.mkdir(root .. '/sub'))
assert(s.write_file(root .. '/sub/a.lua', 'before\n搜索 timeout\nafter\n'))
assert(s.write_file(root .. '/b.md', 'timeout timeout\nnext timeout'))
assert(s.write_file(root .. '/binary.lua', 'timeout\0binary'))
assert(s.write_file(root .. '/invalid.lua', 'timeout\255'))
assert(s.write_file(root .. '/.hidden.lua', 'timeout'))
assert(s.write_file(root .. '/skip.txt', 'timeout'))
write(string.rep('x',1022) .. 'timeout' .. string.rep('z',4100) .. '\ntimeout\n')
local options = {query='timeout', include={'*.lua','*.md'}, context_lines=1,max_matches=1,max_bytes=4096}
local seen, total = {}, 0
repeat
    page = assert(s.grep_files(root, options))
    assert(#json.encode(page) <= options.max_bytes)
    assert(page.complete or (page.reason and page.next_cursor))
    for _, match in ipairs(page.matches) do
        local key = match.path .. ':' .. match.line
        assert(not seen[key], 'duplicate ' .. key); seen[key] = true; total = total + 1
        assert(match.version and match.column >= 1)
        if match.path == root .. '/sub/a.lua' then
            assert(match.line == 2 and match.column == 4 and match.snippet == '搜索 timeout')
            assert(match.before[1].text == 'before' and match.after[1].text == 'after')
        end
        if match.path == path and match.line == 1 then assert(match.column == 1023 and match.truncated) end
    end
    options.cursor = page.next_cursor
until page.complete
assert(total == 5, total)
local limit = assert(s.grep_files(root, {query='timeout',max_entries=1}))
assert(not limit.complete and limit.reason == 'entry_limit' and limit.next_cursor)
limit = assert(s.grep_files(root, {query='timeout',max_depth=0}))
assert(not limit.complete and limit.reason == 'depth_limit')
limit = assert(s.grep_files(root, {query='timeout',max_files=1}))
assert(not limit.complete and limit.next_cursor)
local changed = {query='other',cursor=limit.next_cursor}
failure('invalid_cursor', s.grep_files, root, changed)
assert(s.write_file(root .. '/new.lua','new'))
failure('stale_cursor', s.grep_files, root, {query='timeout',cursor=limit.next_cursor})
assert(not pcall(s.read_lines, '/etc/passwd'))
assert(not pcall(s.edit_file, '/system/forbidden', {}))
assert(not pcall(s.read_lines, path .. '.claw-edit.bak'))
assert(not pcall(s.write_file, path .. '.CLAW-EDIT.BAK', 'bad'))
assert(not pcall(s.grep_files, root, {query=''}))
assert(not pcall(s.grep_files, root, {query='a\nb'}))
-- Repeated calls and caught errors must release call-scoped work and the mutex.
for i = 1, 100 do
    assert(s.read_lines(path,{max_lines=1}))
    assert(not pcall(s.read_lines,path,{max_lines=0}))
end
assert(s.remove_tree(root))
print('PASS: numbered UTF-8 pagination, versioned literal edits, bounded search/context/cursors')
return true
