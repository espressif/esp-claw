local thread = require("thread")
local runtime = require("runtime")
local jobs, err = thread.list()
if not jobs then return nil, err end
local stopped = require("json").array({})
local current = runtime.context().job_id
for _, job in ipairs(jobs) do
    if job.job_id ~= current and (not args.exclusive or args.exclusive == "" or job.exclusive == args.exclusive) and
       (job.status == "queued" or job.status == "running" or job.status == "stopping") then
        local receipt, failure = thread.stop(job.job_id)
        if not receipt then return nil, failure end
        stopped[#stopped+1] = receipt
    end
end
return stopped
