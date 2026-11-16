local s, json = require('storage'), require('json')
local fault = require('storage_test_fault')
local root = s.get_root_dir()
local fixture = json.decode(s.read_file(root .. '/oracle.json'))
for _, case in ipairs(fixture.cases) do
    local path = root .. '/case.txt'
    assert(s.write_file(path, case.text))
    assert(s.read_lines(path).version == case.version)
    local result = assert(s.edit_file(path, {expected_version=case.version,edits=case.edits}))
    assert(s.read_file(path) == case.result and result.version == case.new_version)
end
local large = root .. '/large.lua'
assert(s.read_lines(large).version == fixture.large_version)
local page = assert(s.grep_files(root .. '/fixtures', {query='needle',max_scan_bytes=8192,context_lines=0}))
assert(not page.complete and page.reason == 'scan_limit' and page.required_scan_bytes > 8192)
page = assert(s.grep_files(root .. '/fixtures', {query='needle',max_scan_bytes=1048576,cursor=page.next_cursor,context_lines=0}))
assert(page.complete and #page.matches == 1 and page.matches[1].column == 4094)
local result = assert(s.edit_file(large,{expected_version=fixture.large_version,edits={{old_text='needle',new_text='replacement'}}}))
assert(result.version == fixture.large_new_version and result.bytes_before > 256*1024)
local path = root .. '/recover.txt'
local function prepare()
    fault(); assert(s.write_file(path,'original')); return s.read_lines(path).version
end
local function attempt(version)
    return s.edit_file(path,{expected_version=version,edits={{old_text='original',new_text='updated'}}})
end
local version = prepare()
for _, size in ipairs({8192,65}) do
    for _, operation in ipairs({
        function() return s.read_lines(path) end,
        function() return attempt(version) end,
        function() return s.grep_files(root..'/fixtures',{query='needle'}) end,
    }) do
        fault(0,0,false,size)
        assert(not pcall(operation),'allocation failure must unwind the storage call')
        fault()
        assert(s.read_file(path)=='original')
    end
end
fault(0,0,true)
local r,e = attempt(version); assert(r == nil and e.code == 'io_error')
fault(); assert(s.read_file(path) == 'original')
version = prepare();fault(1)
r,e = attempt(version); assert(r == nil and e.code == 'commit_failed')
fault(); assert(s.read_file(path) == 'original') -- journal before first rename
version = prepare();fault(2)
r,e = attempt(version); assert(r == nil and e.code == 'commit_failed')
fault(); assert(s.read_file(path) == 'original') -- rollback succeeded
version = prepare();fault(2,3)
r,e = attempt(version); assert(r == nil and e.code == 'recovery_required')
-- Leave journal + backup + complete replacement for a fresh runtime instance.
fault()
print('PASS: independent SHA256 oracle, streaming large files, scan limits, fsync/rename failures')
return true
