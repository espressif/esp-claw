-- Projects pkg.jobs() into a keyed board and detects start/stop transitions.
local JobBoard = {}

local ACCOUNT_KEY = "account"
local TRANSFER_PHASES = { download = true, upload = true }
local PERCENT = 100

function JobBoard.key_for(job)
    if job.action == "login" or job.action == "logout" then return ACCOUNT_KEY end
    if job.package and job.action ~= "refresh" and job.action ~= "check" then
        return job.kind .. ":" .. job.package
    end
    return nil
end

function JobBoard.is_running(job)
    return job.state == "queued" or job.state == "running"
end

-- Returns active[key] = job and whether the active key set changed.
function JobBoard.project(jobs, previous_active)
    local active, seen_keys = {}, {}
    for _, job in ipairs(jobs) do
        local key = JobBoard.key_for(job)
        if JobBoard.is_running(job) and key then
            active[key] = job
            seen_keys[key] = true
        end
    end
    local changed = false
    for key in pairs(active) do
        if not previous_active[key] then changed = true; break end
    end
    if not changed then
        for key in pairs(previous_active) do
            if not active[key] then changed = true; break end
        end
    end
    return active, changed
end

function JobBoard.status_text(job, t)
    if job.state == "queued" then return t("phase_queued"), nil end
    local phase = job.phase or "resolve"
    if TRANSFER_PHASES[phase] and job.total > 0 then
        local ratio = math.min(1, job.done / job.total)
        return string.format("%s %d%%", t("phase_" .. phase), math.floor(ratio * PERCENT)), ratio
    end
    return t("phase_" .. phase), nil
end

return JobBoard
