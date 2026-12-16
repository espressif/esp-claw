-- App Store: browse Skills Lab and install, update or remove Apps and skills through the native pkg service.
-- Jobs run in the service, so they keep going after the store closes; this script only renders their state.
local lvgl, pkg, storage, wait = require("lvgl"), require("pkg"), require("storage"), require("wait")
local display_shape = require("display_shape")
local text = require("store_text")
local View = require("store_view")

local S = lvgl.SYMBOL
local KINDS = { "app", "skill" }
local TAB_ICONS = { app = S.TH_LARGE, skill = S.PUZZLE_PIECE, installed = S.DOWNLOAD, me = S.USER_CIRCLE }
local TAB_TEXT = { app = "apps", skill = "skills", installed = "installed", me = "me" }
local TAB_ORDER = { "app", "skill", "installed", "me" }
local ACCOUNT_KEY = "account"
local TRANSFER_PHASES = { download = true, upload = true }
local CATALOG_LANG = { zh = "zh-cn" } -- Store description language per UI language; English is the default
local PERCENT = 100
local launch = args or {}
-- A shape in args overrides the board outline and draws a preview mask, for testing on other panels.
local shape_override = launch.shape and { shape = launch.shape, corner_radius = launch.corner_radius } or nil
local app_data = storage.join_path(storage.get_root_dir(), "app_data")
local language_path = storage.join_path(app_data, "app_store_language")

local state = {
    language = "en", tab = "app", page = "list", selected = nil, confirm = nil, notice = "",
    catalogs = {}, -- [kind] = {pages, items, has_more, load_job, more_job, error}
    installed = {}, updates = 0,
    receipts = {}, receipt_list = {}, -- pkg.installed() entries by key and in store order
    active = {},   -- [key] = queued or running install, remove, publish or sign-in job
    mine = {},     -- [job id] = what this session started
    account = { signed_in = false },
    my_packages = {}, -- "Me" tab: the account entry followed by every writable package
    published = {},   -- [key] = {version, result} of publishes finished in this session
    icon_waiting = {}
}
local t = text.new(state.language)
local view, running, dirty = nil, true, true

for _, kind in ipairs(KINDS) do state.catalogs[kind] = { pages = 1, items = {}, has_more = false } end

local function key_of(kind, id)
    return kind .. ":" .. id
end

local function is_running(job)
    return job.state == "queued" or job.state == "running"
end

-- JSON null decodes to a truthy lightuserdata sentinel; convert it to nil so missing fields stay falsy.
local function strip_nulls(value)
    if type(value) == "userdata" then return nil end
    if type(value) == "table" then
        for k, v in pairs(value) do value[k] = strip_nulls(v) end
    end
    return value
end

local function error_text(err)
    return t(text.error_key(type(err) == "table" and err.code or err))
end

local function query(kind, page)
    return { kind = kind, page = page, lang = CATALOG_LANG[state.language] }
end

-- --- Settings ---

local function load_language()
    local file = io.open(language_path, "rb")
    if file then
        local value = file:read("l")
        file:close()
        state.language = value == "zh" and "zh" or "en"
    end
    t = text.new(state.language)
end

local function save_language()
    if not storage.exists(app_data) then storage.mkdir(app_data) end
    local file, err = io.open(language_path, "wb")
    if not file then print("[AppStore] save language: " .. tostring(err)); return end
    file:write(state.language)
    file:close()
end

-- --- Local state ---

local function load_receipts()
    state.receipts, state.receipt_list = {}, {}
    for _, kind in ipairs(KINDS) do
        for _, receipt in ipairs(strip_nulls(pkg.installed(kind)) or {}) do
            receipt.kind = kind
            state.receipts[key_of(kind, receipt.id)] = receipt
            state.receipt_list[#state.receipt_list + 1] = receipt
        end
    end
end

local function catalog_entry(kind, item)
    local key = key_of(kind, item.id)
    local receipt = state.receipts[key]
    item.kind, item.key, item.name = kind, key, item.name or item.id
    item.latest_version, item.version = item.version, receipt and receipt.version
    return item
end

local function load_catalog(kind)
    local catalog = state.catalogs[kind]
    local items, has_more, pages = {}, false, 0
    for page_number = 1, catalog.pages do
        local page = strip_nulls(pkg.catalog(query(kind, page_number)))
        if not page then break end
        for _, item in ipairs(page.items) do items[#items + 1] = catalog_entry(kind, item) end
        has_more, pages = page.has_more, page_number
    end
    catalog.items, catalog.has_more, catalog.pages = items, has_more, math.max(1, pages)
end

local function find_item(key)
    for _, kind in ipairs(KINDS) do
        for _, item in ipairs(state.catalogs[kind].items) do
            if item.key == key then return item end
        end
    end
end

local function load_installed()
    local list, updates = {}, 0
    for _, receipt in ipairs(state.receipt_list) do
        local key = key_of(receipt.kind, receipt.id)
        local item = find_item(key) or {}
        list[#list + 1] = {
            kind = receipt.kind, id = receipt.id, key = key, name = item.name or receipt.id, description = item.description,
            icon_url = item.icon_url, author = item.author, size = item.size, peripherals = item.peripherals,
            version = receipt.version, latest_version = receipt.latest_version or item.latest_version,
            state = item.state or (receipt.update and "update" or "installed")
        }
        if receipt.update then updates = updates + 1 end
    end
    state.installed, state.updates = list, updates
end

local function account_entry()
    local account = state.account
    local name = account.user_code or (account.signed_in and account.account and "@" .. account.account) or t("account")
    local hint = account.user_code and t("login_steps", account.verification_uri or "") or
        account.signed_in and t("account_signed_in_hint") or t("account_hint")
    return { kind = "account", key = ACCOUNT_KEY, state = "account", name = name, description = hint }
end

local function load_my_packages()
    state.account = strip_nulls(pkg.account()) or { signed_in = false }
    local list = { account_entry() }
    for _, kind in ipairs(KINDS) do
        for _, package in ipairs(strip_nulls(pkg.packages(kind)) or {}) do
            local key = key_of(kind, package.id)
            local item = find_item(key) or {}
            list[#list + 1] = {
                kind = kind, id = package.id, key = key, name = item.name or package.id, icon_url = item.icon_url,
                source = package.source, state = "publish",
                description = t(package.source == "store" and "source_store" or "source_local")
            }
        end
    end
    state.my_packages = list
end

local function current_items()
    if state.tab == "installed" then return state.installed end
    if state.tab == "me" then return state.my_packages end
    return state.catalogs[state.tab].items
end

local function reload()
    load_receipts()
    for _, kind in ipairs(KINDS) do load_catalog(kind) end
    load_installed()
    load_my_packages()
    -- Keep the open detail on the reloaded copy of its entry.
    if state.selected then
        local key, found = state.selected.key, nil
        for _, entry in ipairs(current_items()) do
            if entry.key == key then found = entry end
        end
        state.selected = found or find_item(key)
        if not state.selected then state.page = "list" end
    end
    dirty = true
end

-- --- Jobs ---

local function start(kind_of_job, call, ...)
    local job, err = call(...)
    if not job then
        state.notice = err and err.code == "busy" and t("busy") or error_text(err)
        dirty = true
        return nil
    end
    state.mine[job] = kind_of_job
    return job
end

local function refresh(kind, page)
    local catalog = state.catalogs[kind]
    if (page == 1 and catalog.load_job) or (page > 1 and catalog.more_job) then return end
    local job = start({ action = "refresh", kind = kind, page = page }, pkg.refresh, query(kind, page))
    if page == 1 then catalog.load_job = job else catalog.more_job = job end
    catalog.error, dirty = nil, true
end

-- A quiet check runs at launch and only surfaces failures.
local function check_updates(quiet)
    for _, kind in ipairs(KINDS) do start({ action = "check", kind = kind, quiet = quiet }, pkg.check, kind) end
    if not quiet then state.notice, dirty = t("phase_check"), true end
end

local function track(entry, job)
    if job then
        state.active[entry.key] = { id = job, state = "queued", done = 0, total = 0 }
        state.confirm, dirty = nil, true
    end
end

local function install(entry, replace)
    track(entry, start({ action = "install", entry = entry }, pkg.install, entry.kind, entry.id, { replace = replace }))
end

local function remove(entry)
    track(entry, start({ action = "remove", entry = entry }, pkg.remove, entry.kind, entry.id))
end

local function publish(entry)
    track(entry, start({ action = "publish", entry = entry }, pkg.publish, entry.kind, entry.id))
end

local function login(entry)
    track(entry, start({ action = "login" }, pkg.login))
end

local function logout(entry)
    track(entry, start({ action = "logout" }, pkg.logout))
end

local function finish(info, job)
    if info.action == "refresh" then
        local catalog = state.catalogs[info.kind]
        -- Jobs started before a language switch no longer belong to the shown catalog.
        if catalog.load_job ~= job.id and catalog.more_job ~= job.id then return end
        if catalog.load_job == job.id then catalog.load_job = nil end
        if catalog.more_job == job.id then catalog.more_job = nil end
        if job.state == "done" then
            catalog.pages = math.max(catalog.pages, info.page)
        elseif job.error and job.error.code ~= "cancelled" then
            catalog.error, state.notice = job.error.code, error_text(job.error)
        end
        return
    end
    if info.action == "check" then
        if job.state ~= "done" then
            state.notice = error_text(job.error)
        elseif not info.quiet then
            state.notice = t("done_checked")
        end
        return
    end
    if info.action == "login" or info.action == "logout" then
        local account = state.account.account
        state.notice = job.state ~= "done" and error_text(job.error) or info.action == "logout" and t("done_logout") or
            account and t("done_login", account) or t("state_signed_in")
        return
    end
    local name = info.entry.name
    if info.action == "publish" then
        if job.state == "done" then
            state.published[info.entry.key] = { version = job.version, result = job.result }
            state.notice = t(job.result == "submitted" and "done_submitted" or "done_uploaded", name, job.version)
        else
            state.notice = error_text(job.error)
        end
        return
    end
    if job.state ~= "done" then
        state.notice = error_text(job.error)
    elseif job.result == "removed" then
        state.notice = t("done_removed", name)
    elseif job.result == "updated" then
        state.notice = t("done_updated", name)
    elseif job.result == "up_to_date" then
        state.notice = t("done_up_to_date", name)
    else
        state.notice = t(info.entry.kind == "app" and "done_installed_app" or "done_installed", name)
    end
end

local function poll_icons()
    for url in pairs(state.icon_waiting) do
        local path, err = pkg.icon(url)
        if path or not err or err.code ~= "pending" then
            state.icon_waiting[url] = nil
            dirty = dirty or path ~= nil
        end
    end
end

local function job_key(job)
    if job.action == "login" or job.action == "logout" then return ACCOUNT_KEY end
    return job.package and job.action ~= "refresh" and job.action ~= "check" and key_of(job.kind, job.package) or nil
end

local function account_changed(account)
    local old = state.account
    return account.signed_in ~= old.signed_in or account.account ~= old.account or account.user_code ~= old.user_code
end

-- Re-reads job state after a watcher signal; structural changes rebuild the screen, progress only updates texts.
local function on_change()
    local jobs, active, seen = strip_nulls(pkg.jobs()) or {}, {}, {}
    local account = strip_nulls(pkg.account()) or { signed_in = false }
    local changed = account_changed(account)
    state.account = account
    for _, job in ipairs(jobs) do
        seen[job.id] = job
        local key = job_key(job)
        if is_running(job) and key then active[key] = job end
    end
    for key in pairs(active) do changed = changed or not state.active[key] end
    for key in pairs(state.active) do changed = changed or not active[key] end
    state.active = active
    for id, info in pairs(state.mine) do
        local job = seen[id]
        if not job or not is_running(job) then
            state.mine[id], changed = nil, true
            if job then
                finish(info, job)
            elseif info.action == "refresh" then
                finish(info, { id = id, state = "cancelled" })
            end
        end
    end
    poll_icons()
    if changed then reload() end
end

-- --- Presentation ---

local function icon_path(url)
    local path, err = pkg.icon(url)
    if not path and err and err.code == "pending" then state.icon_waiting[url] = true end
    return path
end

local function job_status(job)
    if job.state == "queued" then return t("phase_queued"), nil end
    local phase = job.phase or "resolve"
    if TRANSFER_PHASES[phase] and job.total > 0 then
        local ratio = job.done / job.total
        return string.format("%s %d%%", t("phase_" .. phase), math.floor(ratio * PERCENT)), ratio
    end
    return t("phase_" .. phase), nil
end

local function confirming(entry, what)
    return state.confirm == entry.key .. "#" .. what
end

-- Status line and the single primary action of an entry.
local function describe(entry)
    local job = state.active[entry.key]
    if job then
        local status, ratio = job_status(job)
        return { status = status, tone = "accent", cancel = true, progress = ratio or 0 }
    end
    local st = entry.state
    if st == "available" then
        return { status = t("state_available"), tone = "muted", action_icon = S.DOWNLOAD, action = t("install"), action_kind = "accent" }
    elseif st == "update" then
        local confirm = confirming(entry, "remove")
        return { status = confirm and t("confirm_remove") or t("state_update"), tone = confirm and "danger" or "accent", action_icon = S.REFRESH, action = t("update"), action_kind = "accent", secondary = true }
    elseif st == "installed" then
        local confirm = confirming(entry, "remove")
        return { status = confirm and t("confirm_remove") or t("state_installed"), tone = confirm and "danger" or "accent", action_icon = confirm and S.WARNING or S.TRASH, action = t("remove"), action_kind = "danger" }
    elseif st == "local" then
        local confirm = confirming(entry, "replace")
        local removing = confirming(entry, "remove")
        local status = confirm and t("confirm_replace") or removing and t("confirm_remove") or t("state_local")
        return { status = status, tone = (confirm or removing) and "danger" or "muted", action_icon = confirm and S.WARNING or S.DOWNLOAD, action = t("replace"), action_kind = "accent", secondary = true }
    elseif st == "too_large" then
        return { status = t("state_too_large"), tone = "danger" }
    elseif st == "account" then
        if state.account.signed_in then
            local confirm = confirming(entry, "logout")
            return { status = confirm and t("confirm_logout") or t("state_signed_in"), tone = confirm and "danger" or "accent", action_icon = S.SIGN_OUT_ALT, action = t("logout"), action_kind = "danger" }
        end
        return { status = t("state_signed_out"), tone = "muted", action_icon = S.SIGN_IN_ALT, action = t("login"), action_kind = "accent" }
    elseif st == "publish" then
        if not state.account.signed_in then return { status = t("state_sign_in_first"), tone = "muted" } end
        local last, confirm = state.published[entry.key], confirming(entry, "publish")
        local status = confirm and t("confirm_publish") or
            last and t(last.result == "submitted" and "state_submitted" or "state_uploaded", last.version) or
            t(entry.source == "store" and "state_from_store" or "state_publishable")
        return { status = status, tone = (confirm or last) and "accent" or "muted", action_icon = S.UPLOAD, action = t("publish"), action_kind = "accent" }
    end
    return { status = t(st == "builtin" and "state_builtin" or "state_installed"), tone = "muted" }
end

local function model()
    local tabs = {}
    for _, id in ipairs(TAB_ORDER) do
        tabs[#tabs + 1] = { id = id, text = t(TAB_TEXT[id]), icon = TAB_ICONS[id], badge = id == "installed" and state.updates > 0 and tostring(state.updates) or nil }
    end
    local footer, empty
    if state.tab == "installed" then
        empty = t("empty_installed")
    elseif state.tab == "me" then
        empty = t("empty")
    else
        local catalog = state.catalogs[state.tab]
        footer = catalog.more_job and "loading" or catalog.has_more and "more" or nil
        empty = catalog.load_job and t("loading") or catalog.error and error_text(catalog.error) or t("empty")
    end
    local progress
    for _, job in pairs(state.active) do
        if job.total > 0 then progress = job.done / job.total end
    end
    return {
        t = t, tab = state.tab, tabs = tabs, page = state.page, items = current_items(), footer = footer, empty = empty,
        selected = state.selected, notice = state.notice ~= "" and state.notice or t("ready"), progress = progress,
        title = state.page == "detail" and state.selected and state.selected.name or t(TAB_TEXT[state.tab]),
        language_button = state.language == "zh" and "EN" or "中", describe = describe, icon_path = icon_path
    }
end

-- --- User intents ---

local actions = {}

function actions.back()
    if state.page == "detail" then
        state.page, state.selected, state.confirm, dirty = "list", nil, nil, true
    else
        running = false
    end
end

function actions.tab(id)
    state.tab, state.page, state.selected, state.confirm, dirty = id, "list", nil, nil, true
end

function actions.select(entry)
    state.selected, state.page, state.confirm, dirty = entry, "detail", nil, true
end

function actions.refresh()
    if state.tab == "installed" then
        check_updates()
    elseif state.tab == "me" then
        reload()
    else
        refresh(state.tab, 1)
    end
end

function actions.more()
    refresh(state.tab, state.catalogs[state.tab].pages + 1)
end

-- Destructive actions take a second tap on the same entry and button.
local function confirm_then(entry, what, action)
    if confirming(entry, what) then
        action()
    else
        state.confirm, dirty = entry.key .. "#" .. what, true
    end
end

function actions.primary(entry)
    local st = entry.state
    if st == "available" or st == "update" then
        install(entry, false)
    elseif st == "installed" then
        confirm_then(entry, "remove", function() remove(entry) end)
    elseif st == "local" then
        confirm_then(entry, "replace", function() install(entry, true) end)
    elseif st == "account" and state.account.signed_in then
        confirm_then(entry, "logout", function() logout(entry) end)
    elseif st == "account" then
        login(entry)
    elseif st == "publish" and state.account.signed_in then
        confirm_then(entry, "publish", function() publish(entry) end)
    end
end

-- Removal next to the primary action of updatable and local entries.
function actions.secondary(entry)
    confirm_then(entry, "remove", function() remove(entry) end)
end

function actions.cancel(entry)
    local job = state.active[entry.key]
    if job then pkg.cancel(job.id) end
end

function actions.language()
    state.language = state.language == "zh" and "en" or "zh"
    t = text.new(state.language)
    save_language()
    state.notice = ""
    for _, kind in ipairs(KINDS) do
        local catalog = state.catalogs[kind]
        catalog.pages, catalog.load_job, catalog.more_job = 1, nil, nil
    end
    reload()
    for _, kind in ipairs(KINDS) do refresh(kind, 1) end
end

-- --- Main loop ---

local function run()
    lvgl.init()
    load_language()
    local screen = lvgl.create_screen()
    local width, height = screen:get_size()
    assert(width >= 125 and height >= 240, "App Store needs a 125x240 or larger display")
    view = View.new(screen, display_shape.new(width, height, shape_override), shape_override ~= nil)
    local watch <close>, err = pkg.watch()
    if not watch then state.notice = error_text(err) end
    reload()
    for _, kind in ipairs(KINDS) do refresh(kind, 1) end
    if next(state.receipts) then check_updates(true) end
    local events = lvgl.events()
    local sources = watch and { events, watch } or { events }
    while running do
        if dirty then
            dirty = false
            view:render(model(), actions)
        end
        local ready = wait.any(sources)
        if ready[events] then lvgl.process_events(0, 8) end
        if watch and ready[watch] and watch:take() then
            on_change()
            if not dirty then view:update(model()) end
        end
    end
end

local ok, err = xpcall(run, debug.traceback)
if view then view:close() end
lvgl.deinit()
if not ok then error(err) end
