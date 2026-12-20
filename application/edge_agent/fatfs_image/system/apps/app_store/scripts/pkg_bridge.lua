-- Thin bridge over pkg: null stripping and one-shot snapshots for the session.
local Bridge = {}

-- JSON null decodes to a truthy lightuserdata sentinel; convert it to nil.
function Bridge.strip_nulls(v)
    if type(v) == "userdata" then return nil end
    if type(v) == "table" then
        for k, x in pairs(v) do v[k] = Bridge.strip_nulls(x) end
    end
    return v
end

function Bridge.snapshot(pkg)
    return {
        jobs = Bridge.strip_nulls(pkg.jobs()) or {},
        account = Bridge.strip_nulls(pkg.account()) or { signed_in = false },
    }
end

return Bridge
