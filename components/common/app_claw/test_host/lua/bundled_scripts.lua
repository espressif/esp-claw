local load = loadfile
local json = require('json')
debug, io = nil, nil
package.path = repo_root .. '/components/lua_modules/lua_module_system/lib/?.lua;' .. package.path
local effects, stored, rules = {}, {}, {}
local fail_schedule, fail_publish, fail_http = false, false, false
package.preload.scheduler = function() return {add=function(item)
    effects[#effects+1]='schedule'
    if fail_schedule then return nil,{code='storage',message='disk full'} end
    stored[#stored+1]=item
    return {id=item.id,status='saved'}
end} end
package.preload.router = function() return {
    add=function(rule) effects[#effects+1]='rule'; rules[rule.id]=rule; return {status='saved'} end,
    remove=function(id) effects[#effects+1]='remove_rule'; rules[id]=nil; return {status='removed'} end,
} end
local script = repo_root .. '/application/edge_agent/fatfs_image/system/skills/scheduled_task/scripts/add_scheduled_task.lua'
args={task_id='reminder',kind='interval',interval_ms=60000,mode='send_message',text='Drink',chat_channel='qq',chat_id='chat'}
local result=assert(load(script))()
assert(result.router_rule_id=='reminder_notify' and #stored==1)
assert(rules.reminder_notify.actions[1].type=='run_script')
assert(rules.reminder_notify.actions[1].input.args.message=='Drink')
fail_schedule=true
args.task_id='failure'
local ok,err=pcall(assert(load(script)))
assert(not ok and err:find('disk full',1,true) and rules.failure_notify==nil)
assert(effects[#effects]=='remove_rule' and #stored==1)
local before=#effects
args.mode='run_script';args.script_path='/data/../bad.lua'
assert(not pcall(assert(load(script))) and #effects==before)
local files,dirs,removed,published,requests={},{['/data']=true},{},{},{}
local root='/data/nested'
dirs[root]=true
package.preload.storage=function() return {
    get_root_dir=function()return root end,
    join_path=function(...)return table.concat({...},'/') end,
    exists=function(p)return files[p]~=nil or dirs[p] or false end,
    mkdir=function(p)assert(p:sub(1,#root)==root);dirs[p]=true end,
    write_file=function(p,v)files[p]=v;return true end,
    read_file=function(p)return assert(files[p]) end,
    rename=function(a,b)
        if files[a] then files[b]=files[a];files[a]=nil
        else for p,v in pairs(files) do if p:sub(1,#a+1)==a..'/' then files[b..p:sub(#a+1)]=v;files[p]=nil end end;dirs[b]=true;dirs[a]=nil end
        return true
    end,
    remove=function(p)files[p]=nil;dirs[p]=nil;return true end,
    remove_tree=function(p)removed[#removed+1]=p;return true end,
    listdir=function()return {} end,
    get_free_space=function()return {free=1000000} end,
} end
package.preload.thread=function()return {sync={queue_send=function()return true end}} end
package.preload.app=function()return {
    publish=function(id)published[#published+1]=id;if fail_publish then return nil,{message='publication uncertain'} end;return {app_id=id} end,
    remove=function(id)removed[#removed+1]=id;return {app_id=id} end,
} end
package.preload.http=function()return {request=function(o)
    assert(o.max_bytes and o.timeout_ms and not o.save_path)
    requests[#requests+1]=o
    if fail_http then return nil,{message='network error'} end
    if o.output_path then
        files[o.output_path]=o.url:find('launcher.json',1,true) and json.encode({schema_version=1,id='fixture',entry='main.lua'}) or 'return true'
        return {status=200,output_path=o.output_path,bytes=10}
    end
    return {status=200,body=json.encode({kind='app',name='fixture',files={'launcher.json','main.lua'}})}
end} end
script=repo_root..'/application/edge_agent/fatfs_image/system/apps/app_store/scripts/store_worker.lua'
args={action='install',id='fixture',server='https://example.test',queue='q'}
fail_publish=true
assert(load(script))()
assert(#published==1 and #requests==3)
assert(files[root..'/apps/fixture/launcher.json']) -- keep uncertain published state
assert(not json.decode(files[root..'/cache/app_store/result.json']).ok)
for _,p in ipairs(removed) do assert(p~=root..'/apps/fixture') end
args={action='install',id='other',server='https://example.test',queue='q'}
fail_http=true
local calls=#requests
assert(load(script))()
assert(#requests==calls+1 and #published==1) -- no retry/publication after failure
print('PASS: bundled workflows use typed values, preserve uncertain effects and do not retry')
