local display = require("display")
local time = require("time")
local options = type(args) == "table" and args or {}

if options.exit_without_close then
    local screen = assert(display.open())
    screen:beginFrame({ clear = "#000000" })
    screen:endFrame()
    print("[display_busy_contract] task exit without close")
    if options.raise_error then error("intentional task error") end
elseif options.expect_busy then
    local screen, err = display.open()
    assert(screen == nil and err.code == "busy", "cross-task open must be busy")
    local status = display.status()
    assert(status.state == "busy" and status.job_id ~= nil, "status must name the owner")
    print("[display_busy_contract] PASS busy")
elseif options.expect_free then
    local screen <close> = assert(display.open(), "a finished owner must have released the screen")
    print("[display_busy_contract] PASS free")
else
    local hold_ms = math.tointeger(options.hold_ms or 5000)
    assert(hold_ms and hold_ms > 0 and hold_ms <= 30000)
    do
        local screen <close> = assert(display.open())
        print("[display_busy_contract] holding screen")
        time.sleep_ms(hold_ms)
    end
    print("[display_busy_contract] PASS released")
end
