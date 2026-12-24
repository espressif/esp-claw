-- App Store entry: wires pkg, session, and view. Jobs keep running after the store closes.
local lvgl, pkg, wait = require("lvgl"), require("pkg"), require("wait")
local app_data = require("app_data")
local display_shape = require("display_shape")
local text = require("store_text")
local Session = require("session")
local Bridge = require("pkg_bridge")
local View = require("store_view")

local launch = args or {}
local shape_override = launch.shape and { shape = launch.shape, corner_radius = launch.corner_radius } or nil

local function save_language(data, language)
    if not data then return false end
    data.language = language
    local saved, err = app_data.save(data)
    if not saved then print("[AppStore] save language: " .. err.message) end
    return saved
end

local function run()
    local data, load_err = app_data.load()
    if not data then print("[AppStore] load language: " .. load_err.message) end
    local language = data and data.language == "zh" and "zh" or "en"
    lvgl.init()
    local screen = lvgl.create_screen()
    local width, height = screen:get_size()
    assert(width >= 125 and height >= 160, "App Store needs a 125x160 or larger display")

    local session = Session.new({
        pkg = pkg,
        text = text,
        language = language,
        t = text.new(language),
        S = lvgl.SYMBOL,
    })
    local view = View.new(screen, display_shape.new(width, height, shape_override), shape_override ~= nil)

    local running = true
    local pending_hint = { remount = true }
    local actions = {}

    local function apply(hint)
        if not hint then return end
        if hint.quit then running = false; return end
        for k, v in pairs(hint) do
            if v then pending_hint[k] = true end
        end
    end

    local function paint()
        if not next(pending_hint) then return end
        local hint = pending_hint
        pending_hint = {}
        view:apply(session:view_model(), actions, hint)
    end

    function actions.back() apply(session:go_back()) end
    function actions.tab(id) apply(session:go_tab(id)) end
    function actions.select(entry) apply(session:go_detail(entry)) end
    function actions.refresh() apply(session:request_refresh()) end
    function actions.more() apply(session:request_more()) end
    function actions.primary(entry) apply(session:primary(entry)) end
    function actions.secondary(entry) apply(session:secondary(entry)) end
    function actions.cancel(entry) apply(session:cancel(entry)) end
    function actions.language() apply(session:switch_language()) end

    local watch <close>, err = pkg.watch()
    if not watch then session.notice = session:error_text(err) end

    session:sync_data()
    apply(session:refresh("app", 1))
    apply(session:refresh("skill", 1))
    if next(session.receipts) then apply(session:check_updates(true)) end

    local events = lvgl.events()
    local sources = watch and { events, watch } or { events }
    while running do
        paint()
        local ready = wait.any(sources)
        if ready[events] then
            local previous = session.language
            lvgl.process_events(0, 8)
            -- Persist only the final selection after LVGL dispatch releases the UI.
            if session.language ~= previous and not save_language(data, session.language) then
                session.notice = session.t("err_storage")
            end
        end
        if watch and ready[watch] and watch:take() then
            apply(session:ingest(Bridge.snapshot(pkg)))
        end
    end
    return view
end

local view
local ok, err = xpcall(function()
    view = run()
end, debug.traceback)
if view then view:close() end
lvgl.deinit()
if not ok then error(err) end
