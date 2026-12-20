-- Entry presenter: one state machine for list rows and detail actions.
-- Input is catalog/receipt data plus session context; output is display-only.
local Presenter = {}

local ACCOUNT_KEY = "account"

local function item_desc(status, tone, icon, action, kind, secondary)
    return { status = status, tone = tone, action_icon = icon, action = action, action_kind = kind, secondary = secondary }
end

function Presenter.account_key()
    return ACCOUNT_KEY
end

-- ctx: { t, S, active, confirm, account, published }
function Presenter.present(entry, ctx)
    local t, S, active, account = ctx.t, ctx.S, ctx.active, ctx.account
    if entry.state == "section" then
        return { status = "", tone = "muted" }
    end

    local job = active[entry.key]
    if job then
        local status, ratio = ctx.job_status(job)
        -- On the Me list, surface the device code instead of a long phase string.
        if entry.state == "account" and account.user_code and (job.phase == "authorize" or not job.phase) then
            status = account.user_code
        end
        return { status = status, tone = "accent", cancel = true, progress = ratio or 0 }
    end

    local function confirming(what)
        return ctx.confirm == entry.key .. "#" .. what
    end

    local st = entry.state
    if st == "available" then
        return item_desc(t("state_available"), "muted", S.DOWNLOAD, t("install"), "accent")
    elseif st == "update" then
        local c = confirming("remove")
        return item_desc(c and t("confirm_remove") or t("state_update"), c and "danger" or "accent", S.REFRESH, t("update"), "accent", true)
    elseif st == "installed" then
        local c = confirming("remove")
        return item_desc(c and t("confirm_remove") or t("state_installed"), c and "danger" or "accent", c and S.WARNING or S.TRASH, t("remove"), "danger")
    elseif st == "local" then
        local c, rem = confirming("replace"), confirming("remove")
        return item_desc(c and t("confirm_replace") or rem and t("confirm_remove") or t("state_local"), (c or rem) and "danger" or "muted", c and S.WARNING or S.DOWNLOAD, t("replace"), "accent", true)
    elseif st == "too_large" then
        return item_desc(t("state_too_large"), "danger")
    elseif st == "account" then
        -- Device code is drawn by the authorize panel; list/status only mirror it.
        if account.user_code then
            return item_desc(account.user_code, "accent")
        end
        if account.signed_in then
            local c = confirming("logout")
            return item_desc(c and t("confirm_logout") or t("state_signed_in"), c and "danger" or "accent", S.SIGN_OUT_ALT, t("logout"), "danger")
        end
        return item_desc(t("state_signed_out"), "muted", S.SIGN_IN_ALT, t("login"), "accent")
    elseif st == "publish" then
        if not account.signed_in then return item_desc(t("state_sign_in_first"), "muted") end
        local last, c = ctx.published[entry.key], confirming("publish")
        local status = c and t("confirm_publish") or last and t(last.result == "submitted" and "state_submitted" or "state_uploaded", last.version) or
            (entry.subtitle or t(entry.source == "store" and "state_from_store" or "state_publishable"))
        return item_desc(status, (c or last) and "accent" or "muted", S.UPLOAD, t("publish"), "accent")
    end
    return item_desc(t(st == "builtin" and "state_builtin" or "state_installed"), "muted")
end

return Presenter
