local load = loadfile
debug, io = nil, nil
package.path = repo_root .. '/components/lua_modules/lua_module_runtime/lib/?.lua;' .. package.path
local effects, stored, rules = {}, {}, {}
local fail_schedule = false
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
local notify=rules.reminder_notify.actions[1]
assert(notify.type=='im_send' and notify.input.channel=='qq' and notify.input.chat_id=='chat' and notify.input.message=='Drink')
fail_schedule=true
args.task_id='failure'
local ok,err=pcall(assert(load(script)))
assert(not ok and err:find('disk full',1,true) and rules.failure_notify==nil)
assert(effects[#effects]=='remove_rule' and #stored==1)
local before=#effects
args.mode='run_script';args.script_path='/data/../bad.lua'
assert(not pcall(assert(load(script))) and #effects==before)
print('PASS: scheduled task emits native actions, rolls back failed schedules and rejects unsafe paths')
