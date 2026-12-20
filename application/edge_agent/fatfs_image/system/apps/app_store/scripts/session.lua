-- Store session: owns route, catalog windows, job board mirror, and produces view models + sync hints.
local Presenter = require("presenter")
local CatalogWindow = require("catalog_window")
local JobBoard = require("job_board")
local Bridge = require("pkg_bridge")

local Session = {}
Session.__index = Session

local KINDS = { "app", "skill" }
local TAB_ORDER = { "app", "skill", "installed", "me" }
local TAB_TEXT = { app = "apps", skill = "skills", installed = "installed", me = "me" }
local ACCOUNT_KEY = Presenter.account_key()
local CATALOG_LANG = { zh = "zh-cn" }

local function key_of(kind, id)
    return kind .. ":" .. id
end

local function account_changed(old, account)
    return account.signed_in ~= old.signed_in or account.account ~= old.account or account.user_code ~= old.user_code
end

function Session.new(opts)
    local self = setmetatable({
        pkg = opts.pkg,
        text = opts.text,
        language = opts.language or "en",
        t = opts.t,
        S = opts.S,
        route = { tab = "app", page = "list", selected = nil },
        confirm = nil,
        notice = "",
        catalogs = {},
        by_key = {},
        installed = {},
        updates = 0,
        receipts = {},
        receipt_list = {},
        active = {},
        mine = {},
        account = { signed_in = false },
        my_packages = {},
        published = {},
        -- Sync generation: remount when route identity changes.
        route_gen = 1,
        data_gen = 1,
    }, Session)
    for _, kind in ipairs(KINDS) do self.catalogs[kind] = CatalogWindow.new(kind) end
    return self
end

function Session:set_language(language, t)
    self.language, self.t = language, t
end

function Session:query(kind, page)
    return { kind = kind, page = page, lang = CATALOG_LANG[self.language] }
end

function Session:error_text(err)
    return self.t(self.text.error_key(type(err) == "table" and err.code or err))
end

function Session:load_receipts()
    self.receipts, self.receipt_list = {}, {}
    for _, kind in ipairs(KINDS) do
        for _, receipt in ipairs(Bridge.strip_nulls(self.pkg.installed(kind)) or {}) do
            receipt.kind = kind
            self.receipts[key_of(kind, receipt.id)] = receipt
            self.receipt_list[#self.receipt_list + 1] = receipt
        end
    end
end

function Session:load_catalogs()
    self.by_key = {}
    for _, kind in ipairs(KINDS) do
        local window = self.catalogs[kind]
        window:rebuild(Bridge.strip_nulls, self.pkg.catalog, function(page)
            return self:query(kind, page)
        end, self.receipts, self.by_key)
    end
end

function Session:load_installed()
    local list, updates = {}, 0
    for _, receipt in ipairs(self.receipt_list) do
        local key = key_of(receipt.kind, receipt.id)
        local item = self.by_key[key] or {}
        list[#list + 1] = {
            kind = receipt.kind, id = receipt.id, key = key, name = item.name or receipt.id, description = item.description,
            icon_url = item.icon_url, author = item.author, size = item.size, peripherals = item.peripherals,
            version = receipt.version, latest_version = receipt.latest_version or item.latest_version,
            state = item.state or (receipt.update and "update" or "installed")
        }
        if receipt.update then updates = updates + 1 end
    end
    self.installed, self.updates = list, updates
end

function Session:load_my_packages()
    local account = Bridge.strip_nulls(self.pkg.account()) or { signed_in = false }
    self.account = account
    -- Keep the list title stable; the device code belongs in the authorize panel, not the row name.
    local name = account.signed_in and account.account and ("@" .. account.account) or self.t("account")
    local hint = account.signed_in and self.t("account_signed_in_hint") or self.t("account_hint")
    local list = {
        {
            kind = "account", key = ACCOUNT_KEY, state = "account", name = name, description = hint,
            user_code = account.user_code, verification_uri = account.verification_uri,
        }
    }
    local packages = {}
    for _, kind in ipairs(KINDS) do
        for _, package in ipairs(Bridge.strip_nulls(self.pkg.packages(kind)) or {}) do
            local key = key_of(kind, package.id)
            local item = self.by_key[key] or {}
            packages[#packages + 1] = {
                kind = kind, id = package.id, key = key, name = item.name or package.id, icon_url = item.icon_url,
                source = package.source, state = "publish",
                subtitle = self.t(package.source == "store" and "state_from_store" or "state_publishable"),
                description = self.t(package.source == "store" and "source_store" or "source_local"),
            }
        end
    end
    if #packages > 0 then
        list[#list + 1] = { kind = "section", key = "section:packages", state = "section", name = self.t("my_packages") }
        for _, package in ipairs(packages) do list[#list + 1] = package end
    end
    self.my_packages = list
end

-- Refresh derived data from pkg without forcing a remount.
function Session:sync_data()
    self:load_receipts()
    self:load_catalogs()
    self:load_installed()
    self:load_my_packages()
    local selected = self.route.selected
    if selected then
        local key, found = selected.key, nil
        for _, entry in ipairs(self:current_items()) do
            if entry.key == key then found = entry; break end
        end
        self.route.selected = found or self.by_key[key]
        if not self.route.selected then
            self.route.page = "list"
            self.route_gen = self.route_gen + 1
        end
    end
    self.data_gen = self.data_gen + 1
end

function Session:current_items()
    local tab = self.route.tab
    if tab == "installed" then return self.installed end
    if tab == "me" then return self.my_packages end
    return self.catalogs[tab].items
end

function Session:bump_route()
    self.route_gen = self.route_gen + 1
    self.confirm = nil
end

function Session:presenter_ctx()
    local self_ref = self
    return {
        t = self.t,
        S = self.S,
        active = self.active,
        confirm = self.confirm,
        account = self.account,
        published = self.published,
        job_status = function(job) return JobBoard.status_text(job, self_ref.t) end,
    }
end

function Session:describe(entry)
    return Presenter.present(entry, self:presenter_ctx())
end

function Session:chrome_progress()
    local progress
    for _, job in pairs(self.active) do
        if job.total > 0 then progress = math.min(1, job.done / job.total) end
    end
    return progress
end

function Session:view_model()
    local TAB_ICONS = { app = self.S.TH_LARGE, skill = self.S.PUZZLE_PIECE, installed = self.S.DOWNLOAD, me = self.S.USER_CIRCLE }
    local tabs = {}
    for _, id in ipairs(TAB_ORDER) do
        tabs[#tabs + 1] = {
            id = id, text = self.t(TAB_TEXT[id]), icon = TAB_ICONS[id],
            badge = id == "installed" and self.updates > 0 and tostring(self.updates) or nil
        }
    end

    local footer, empty
    local tab = self.route.tab
    if tab == "installed" then
        empty = self.t("empty_installed")
    elseif tab == "me" then
        empty = self.t("empty")
    else
        local catalog = self.catalogs[tab]
        footer = catalog.more_job and "loading" or catalog.has_more and "more" or nil
        empty = catalog.load_job and self.t("loading") or catalog.error and self:error_text({ code = catalog.error }) or self.t("empty")
    end

    local selected = self.route.selected
    local title = self.t(TAB_TEXT[tab])
    if self.route.page == "detail" and selected then
        if selected.state == "account" and selected.user_code then
            title = self.t("login")
        else
            title = selected.name
        end
    end
    return {
        t = self.t,
        tab = tab,
        tabs = tabs,
        page = self.route.page,
        items = self:current_items(),
        footer = footer,
        empty = empty,
        selected = selected,
        language_button = self.language == "zh" and "EN" or "中",
        title = title,
        notice = self.notice ~= "" and self.notice or self.t("ready"),
        progress = self:chrome_progress(),
        describe = function(entry) return self:describe(entry) end,
        icon_path = self.pkg.icon,
        route_gen = self.route_gen,
        data_gen = self.data_gen,
    }
end

-- Ingest a pkg snapshot. Returns hint = { remount, list, rows, detail, chrome }.
-- list = structural row changes; rows = status/progress text only.
function Session:ingest(snapshot)
    local hint = { remount = false, list = false, rows = false, detail = false, chrome = false }
    local prev_route_gen = self.route_gen
    local changed = account_changed(self.account, snapshot.account)
    self.account = snapshot.account

    local active, keys_changed = JobBoard.project(snapshot.jobs, self.active)
    changed = changed or keys_changed
    self.active = active

    local seen = {}
    for _, job in ipairs(snapshot.jobs) do seen[job.id] = job end

    for id, info in pairs(self.mine) do
        local job = seen[id]
        if not job or not JobBoard.is_running(job) then
            self.mine[id] = nil
            changed = true
            if job then
                self:finish(info, job)
            elseif info.action == "refresh" then
                self:finish(info, { id = id, state = "cancelled" })
            end
            hint.chrome = true
        end
    end

    if changed then
        self:sync_data()
        hint.list, hint.detail, hint.chrome = true, true, true
        -- Authorize UI swaps between idle account detail and the code panel.
        local selected = self.route.selected
        if selected and selected.key == ACCOUNT_KEY then hint.remount = true end
    else
        -- Progress-only: update chrome and status texts, keep widget tree.
        hint.chrome, hint.rows, hint.detail = true, true, true
    end

    if self.route_gen ~= prev_route_gen then hint.remount = true end
    return hint
end

function Session:finish(info, job)
    if info.action == "refresh" then
        local catalog = self.catalogs[info.kind]
        if catalog.load_job ~= job.id and catalog.more_job ~= job.id then return end
        if catalog.load_job == job.id then catalog.load_job = nil else catalog.more_job = nil end
        if job.state == "done" then
            catalog:mark_page_loaded(info.page)
        elseif job.error and job.error.code ~= "cancelled" then
            catalog.error, self.notice = job.error.code, self:error_text(job.error)
        end
        return
    end
    if info.action == "check" then
        self.notice = job.state ~= "done" and self:error_text(job.error) or (not info.quiet and self.t("done_checked") or self.notice)
        return
    end
    if info.action == "login" or info.action == "logout" then
        local account = self.account.account
        self.notice = job.state ~= "done" and self:error_text(job.error) or info.action == "logout" and self.t("done_logout") or
            account and self.t("done_login", account) or self.t("state_signed_in")
        return
    end
    local name = info.entry.name
    if info.action == "publish" then
        if job.state == "done" then
            self.published[info.entry.key] = { version = job.version, result = job.result }
            self.notice = self.t(job.result == "submitted" and "done_submitted" or "done_uploaded", name, job.version)
        else
            self.notice = self:error_text(job.error)
        end
        return
    end
    if job.state ~= "done" then
        self.notice = self:error_text(job.error)
    elseif job.result == "removed" or job.result == "updated" or job.result == "up_to_date" then
        self.notice = self.t("done_" .. job.result, name)
    else
        self.notice = self.t(info.entry.kind == "app" and "done_installed_app" or "done_installed", name)
    end
end

function Session:start(kind_of_job, call, ...)
    local job, err = call(...)
    if not job then
        self.notice = err and err.code == "busy" and self.t("busy") or self:error_text(err)
        return nil, { chrome = true }
    end
    self.mine[job] = kind_of_job
    return job, nil
end

function Session:refresh(kind, page)
    local catalog = self.catalogs[kind]
    if (page == 1 and catalog.load_job) or (page > 1 and catalog.more_job) then return { chrome = true } end
    local job = self:start({ action = "refresh", kind = kind, page = page }, self.pkg.refresh, self:query(kind, page))
    if not job then return { chrome = true, list = true } end
    if page == 1 then catalog.load_job = job else catalog.more_job = job end
    catalog.error = nil
    return { list = true, chrome = true }
end

function Session:check_updates(quiet)
    for _, kind in ipairs(KINDS) do
        self:start({ action = "check", kind = kind, quiet = quiet }, self.pkg.check, kind)
    end
    if not quiet then self.notice = self.t("phase_check") end
    return { chrome = true }
end

function Session:run_job(entry, info, call, ...)
    local job = self:start(info, call, ...)
    if job then
        self.active[entry.key] = { id = job, state = "queued", done = 0, total = 0 }
        self.confirm = nil
    end
    return { rows = true, detail = true, chrome = true }
end

function Session:confirming(entry, what)
    return self.confirm == entry.key .. "#" .. what
end

function Session:confirm_then(entry, what, action)
    if self:confirming(entry, what) then
        return action()
    end
    self.confirm = entry.key .. "#" .. what
    return { rows = true, detail = true }
end

-- Navigation ---------------------------------------------------------------

function Session:go_back()
    if self.route.page == "detail" then
        self.route.page, self.route.selected = "list", nil
        self:bump_route()
        return { remount = true }
    end
    return { quit = true }
end

function Session:go_tab(id)
    self.route.tab, self.route.page, self.route.selected = id, "list", nil
    self:bump_route()
    return { remount = true }
end

function Session:go_detail(entry)
    if not entry or entry.state == "section" then return {} end
    self.route.selected, self.route.page = entry, "detail"
    self:bump_route()
    return { remount = true }
end

function Session:request_refresh()
    local tab = self.route.tab
    if tab == "installed" then return self:check_updates() end
    if tab == "me" then
        self:sync_data()
        return { list = true, detail = true, chrome = true }
    end
    return self:refresh(tab, 1)
end

function Session:request_more()
    local tab = self.route.tab
    local catalog = self.catalogs[tab]
    return self:refresh(tab, catalog.pages_loaded + 1)
end

function Session:primary(entry)
    local st = entry.state
    if st == "available" or st == "update" then
        return self:run_job(entry, { action = "install", entry = entry }, self.pkg.install, entry.kind, entry.id, { replace = false })
    elseif st == "installed" then
        return self:confirm_then(entry, "remove", function()
            return self:run_job(entry, { action = "remove", entry = entry }, self.pkg.remove, entry.kind, entry.id)
        end)
    elseif st == "local" then
        return self:confirm_then(entry, "replace", function()
            return self:run_job(entry, { action = "install", entry = entry }, self.pkg.install, entry.kind, entry.id, { replace = true })
        end)
    elseif st == "account" and self.account.signed_in then
        return self:confirm_then(entry, "logout", function()
            return self:run_job(entry, { action = "logout" }, self.pkg.logout)
        end)
    elseif st == "account" then
        return self:run_job(entry, { action = "login" }, self.pkg.login)
    elseif st == "publish" and self.account.signed_in then
        return self:confirm_then(entry, "publish", function()
            return self:run_job(entry, { action = "publish", entry = entry }, self.pkg.publish, entry.kind, entry.id)
        end)
    end
    return {}
end

function Session:secondary(entry)
    return self:confirm_then(entry, "remove", function()
        return self:run_job(entry, { action = "remove", entry = entry }, self.pkg.remove, entry.kind, entry.id)
    end)
end

function Session:cancel(entry)
    local job = self.active[entry.key]
    if job then self.pkg.cancel(job.id) end
    return { rows = true, detail = true, chrome = true }
end

function Session:switch_language()
    self.language = self.language == "zh" and "en" or "zh"
    self.t = self.text.new(self.language)
    self.confirm, self.notice = nil, ""
    for _, k in ipairs(KINDS) do self.catalogs[k]:reset_pages() end
    self:sync_data()
    self:bump_route()
    local hints = { remount = true }
    for _, k in ipairs(KINDS) do
        local h = self:refresh(k, 1)
        if h.chrome then hints.chrome = true end
    end
    return hints, self.language
end

function Session:kinds()
    return KINDS
end

return Session
