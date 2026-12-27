-- Skills Lab store actions for the Agent; the native pkg service does the network and storage work.
local pkg = require("pkg")

local a = type(args) == "table" and args or {}
local KINDS = { "app", "skill" }
local KNOWN_KIND = { app = true, skill = true }
local REFRESH_WAIT_MS = 20000
-- Stays below the default 60 s lua_exec timeout; longer jobs keep running and are resumed with `wait`.
local JOB_WAIT_MS = 45000
local DESCRIPTION_MAX_CHARS = 120
local PERCENT = 100
-- Sign-in returns as soon as the code is shown; approval on the phone may take minutes.
local LOGIN_CODE_WAIT_MS = 15000
local LOGIN_POLL_MS = 500
local TRANSFER_PHASES = { download = true, upload = true }

local function failure(err)
    err = type(err) == "table" and err or { code = tostring(err) }
    return { error = err.code, message = err.message }
end

local function shorten(text)
    if type(text) ~= "string" then return nil end
    local cut = utf8.offset(text, DESCRIPTION_MAX_CHARS + 1)
    return cut and (text:sub(1, cut - 1) .. "…") or text
end

local function kinds()
    if a.kind == nil then return KINDS end
    if not KNOWN_KIND[a.kind] then error('args.kind must be "app" or "skill"') end
    return { a.kind }
end

local function package_args()
    if not KNOWN_KIND[a.kind] then error('args.kind must be "app" or "skill"') end
    if type(a.id) ~= "string" or a.id == "" then error("args.id is required") end
    return a.kind, a.id
end

local function summary(job)
    local out = {
        job = job.id, action = job.action, kind = job.kind, id = job.package, state = job.state, result = job.result,
        version = job.version
    }
    if job.state == "queued" or job.state == "running" then
        out.phase = job.phase
        if TRANSFER_PHASES[job.phase] and job.total > 0 then out.progress = math.floor(job.done * PERCENT / job.total) end
    end
    if job.error then out.error, out.message = job.error.code, job.error.message end
    return out
end

-- Waits a bounded time; an unfinished job is reported with its id and keeps running in the service.
local function follow(id, err)
    if not id then return failure(err) end
    local job, wait_err = pkg.wait(id, JOB_WAIT_MS)
    if not job then
        if wait_err and wait_err.code ~= "timeout" then return failure(wait_err) end
        job = pkg.job(id)
        if not job then return { job = id, state = "running" } end
    end
    return summary(job)
end

local function finished(id, err)
    if not id then return nil, err end
    local job, wait_err = pkg.wait(id, REFRESH_WAIT_MS)
    if not job then return nil, wait_err end
    if job.state ~= "done" then return nil, job.error end
    return job
end

local function search_kind(kind)
    local query = { kind = kind, page = a.page, q = a.q, category = a.category, lang = a.lang }
    local ok, err = finished(pkg.refresh(query))
    if not ok then return nil, err end
    local page, page_err = pkg.catalog(query)
    if not page then return nil, page_err end
    local items = {}
    for _, item in ipairs(page.items) do
        items[#items + 1] = {
            id = item.id, name = item.name, version = item.version, state = item.state, size = item.size,
            author = item.author, category = item.category, peripherals = item.peripherals,
            description = shorten(item.description)
        }
    end
    return { items = items, total = page.total, has_more = page.has_more }
end

local actions = {}

function actions.search()
    local out = { page = a.page or 1 }
    for _, kind in ipairs(kinds()) do
        local result, err = search_kind(kind)
        if not result then return failure(err) end
        out[kind] = result
    end
    return out
end

function actions.installed()
    local out = {}
    for _, kind in ipairs(kinds()) do
        local entry = {}
        if a.check then
            local ok, err = finished(pkg.check(kind))
            if not ok then entry.check_error = failure(err) end
        end
        local list, err = pkg.installed(kind)
        if not list then return failure(err) end
        entry.packages = list
        out[kind] = entry
    end
    return out
end

function actions.install()
    local kind, id = package_args()
    return follow(pkg.install(kind, id, { replace = a.replace == true }))
end

function actions.remove()
    return follow(pkg.remove(package_args()))
end

function actions.wait()
    local id = math.tointeger(a.job)
    if not id then error("args.job must be a job id") end
    return follow(id)
end

function actions.cancel()
    local id = math.tointeger(a.job)
    if not id then error("args.job must be a job id") end
    local ok, err = pkg.cancel(id)
    if not ok then return failure(err) end
    return follow(id)
end

local function account_status()
    local status, err = pkg.account()
    if not status then return failure(err) end
    return status
end

local function running_login()
    for _, job in ipairs(pkg.jobs() or {}) do
        if job.action == "login" and (job.state == "queued" or job.state == "running") then return job.id end
    end
    return nil
end

function actions.login()
    local status = account_status()
    if status.error or status.signed_in then return status end
    local id, err = pkg.login()
    if not id and err and err.code == "busy" then id = running_login() end
    if not id then return failure(err) end
    for _ = 1, LOGIN_CODE_WAIT_MS // LOGIN_POLL_MS do
        status = account_status()
        if status.user_code then
            return { job = id, state = "running", phase = "authorize", user_code = status.user_code, verification_uri = status.verification_uri }
        end
        local job, wait_err = pkg.wait(id, LOGIN_POLL_MS)
        if job then return summary(job) end
        if wait_err and wait_err.code ~= "timeout" then return failure(wait_err) end
    end
    local job = pkg.job(id)
    return job and summary(job) or { job = id, state = "running" }
end

function actions.logout()
    return follow(pkg.logout())
end

function actions.account()
    local status = account_status()
    if status.error then return status end
    status.packages = {}
    for _, kind in ipairs(kinds()) do
        local list, err = pkg.packages(kind)
        if not list then return failure(err) end
        status.packages[kind] = list
    end
    return status
end

function actions.publish()
    local kind, id = package_args()
    if a.version ~= nil and type(a.version) ~= "string" then error("args.version must be a string") end
    if a.notes ~= nil and type(a.notes) ~= "string" then error("args.notes must be a string") end
    return follow(pkg.publish(kind, id, { version = a.version, notes = a.notes }))
end

local action = actions[a.action]
if not action then
    error("args.action must be search, installed, install, remove, wait, cancel, login, logout, account or publish")
end
return action()
