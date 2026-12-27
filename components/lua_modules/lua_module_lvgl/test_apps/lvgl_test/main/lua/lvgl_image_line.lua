-- Run as an asynchronous display job; no network or image files are required.
local lvgl = require("lvgl")
local display = require("display")
local time = require("time")

local function rejects(fn)
    local ok = pcall(fn)
    assert(not ok, "expected an argument or stale-handle error")
end

local function solid(width, height, format, color)
    local surface = display.OffscreenCanvas(width, height, { format = format })
    local ctx = surface:getContext("2d")
    ctx.fillStyle = color
    ctx:fillRect(0, 0, width, height)
    return surface
end

lvgl.init()
local picture, line
local ok, err = xpcall(function()
    local screen = lvgl.create_screen()
    screen:set_style({ bg_color = "#101820", pad = 0 })
    local parent = lvgl.object(screen, { x = 20, y = 20, w = 180, h = 180, style = { pad = 0 } })
    assert(parent:set_flag("press_lock", true))
    assert(parent:has_flag("press_lock"))
    assert(parent:set_flag("scrollable", false))
    assert(not parent:has_flag("scrollable"))
    assert(parent:set_flag("clickable", false))
    assert(parent:set_flag("clickable", true))
    assert(parent:set_flag("hidden", true))
    assert(parent:has_flag("hidden"))
    assert(parent:set_flag("hidden", false))
    assert(parent:set_flags({ clickable = true, scrollable = false }))
    rejects(function() parent:set_flag("unknown", true) end)
    rejects(function() parent:set_flag(123, false) end)
    rejects(function() parent:has_flag("unknown") end)
    rejects(function() screen:move_foreground() end)
    rejects(function() screen:move_background() end)
    rejects(function() screen:move_to_index(1) end)
    assert(parent:move_foreground())
    assert(parent:move_background())
    assert(parent:move_to_index(1))
    assert(parent:get_parent() ~= nil)
    picture = lvgl.image(parent, { x = 30, y = 30, w = 33, h = 33 })
    assert(parent:get_child_count() == 1)
    assert(parent:get_child(1) ~= nil)
    -- Odd width covers stride padding; dropping the canvas exercises buffer ownership.
    do
        assert(picture:set_pixels(solid(33, 33, "rgb565", "#f80000")))
    end
    collectgarbage("collect")
    picture:set_pivot(16, 16)
    picture:set_rotation(-450)
    assert(picture:set_scale(320))
    assert(picture:set_scale_x(256))
    assert(picture:set_scale_y(300))
    assert(picture:set_antialias(true))
    assert(picture:set_inner_align("contain"))
    rejects(function() picture:set_scale(0) end)
    rejects(function() picture:set_inner_align("bad_align") end)
    screen:load()
    time.sleep_ms(40)

    rejects(function() picture:set_pixels("short") end)
    rejects(function() picture:set_pixels() end)
    rejects(function() picture:set_pivot(32768, 0) end)
    picture:set_rotation(450)

    line = lvgl.line(parent, { points = {{x=0,y=0}, {x=50,y=50}}, style = { line_color = "#ffffff" } })
    rejects(function() line:set_points({{x=0,y=0}, {x="bad",y=10}}) end)
    rejects(function() lvgl.line(parent, { points = {{x=0,y=0}} }) end)
    assert(line:set_points({{x=0,y=50}, {x=50,y=0}}))
    local points = {}
    for i = 1, 20 do points[i] = { x = i * 4, y = i % 2 * 40 } end
    rejects(function()
        points[20].x = "bad"
        line:set_points(points)
    end)
    points[20].x = 80
    assert(line:set_points(points))
    collectgarbage("collect")

    -- Replace formats and sizes repeatedly while the renderer consumes the source.
    local opaque = solid(33, 33, "rgb888", "#07e000")
    local translucent = solid(31, 31, "argb8888", 0xA00000FF)
    for i = 1, 12 do
        assert(picture:set_pixels(opaque))
        time.sleep_ms(20)
        assert(picture:set_pixels(translucent))
        picture:set_rotation(i * 300)
        line:set_points({{x=0,y=i}, {x=60,y=60-i}})
        time.sleep_ms(20)
    end
    parent:delete()
    rejects(function() parent:move_foreground() end)
    rejects(function() parent:set_flag("hidden", true) end)
    rejects(function() picture:set_rotation(0) end)
    rejects(function() line:set_points({{x=0,y=0}, {x=10,y=10}}) end)

    picture = lvgl.image(screen, { w = 8, h = 8 })
    picture:set_pixels(solid(8, 8, "rgb565", "#000000"))
end, tostring)
lvgl.deinit()
assert(ok, err)
rejects(function() picture:set_rotation(0) end)
print("lvgl image/line regression passed")
