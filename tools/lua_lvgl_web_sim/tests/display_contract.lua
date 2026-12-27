local display = require("display")
local time = require("time")
local function fails(fn)
    assert(not pcall(fn), "expected display error")
end
fails(function() display.open({}) end)
do
    local screen <close> = assert(display.open())
    local ctx = screen:getContext("2d")
    local info = screen:info()
    assert(info.format == "rgb565" and info.buffers == 2 and info.touch)
    assert(info.framebufferBytes == info.width * info.height * 2 * info.buffers)
    assert(screen.width == info.width and screen.height == info.height)
    local busy, err = display.open()
    assert(busy == nil and err.code == "busy" and display.status().state == "busy")
    fails(function() screen:endFrame() end)
    fails(function() ctx:fillRect(0, 0, 4, 4) end)
    assert(screen:beginFrame({clear = "#000000"}) == 0)
    fails(function() screen:beginFrame() end)
    ctx.fillStyle = "#ff0000"
    ctx:fillRect(0, 0, 10, 10)
    ctx.fillStyle = "rgb(0, 255, 0)"
    ctx:fillRect(10, 0, 10, 10)
    ctx.fillStyle = 0xFF0000FF
    ctx:fillRect(20, 0, 10, 10)
    fails(function() ctx.fillStyle = {0, 0, 255} end)
    ctx:save()
    ctx:translate(10, 20)
    ctx:scale(2)
    ctx:beginPath()
    ctx:rect(0, 0, 1.5, 1.5)
    ctx:clip()
    ctx.fillStyle = "#ffffff"
    ctx:fillRect(-5, -5, 20, 20)
    fails(function() ctx:scale(0) end)
    ctx:rotate(math.pi / 2)
    ctx:scale(1, -1)
    ctx:fillRect(0, 0, 4, 2)
    fails(function() ctx:fillShadow(0, 0, 4, 4, 0, 2) end)
    ctx:beginPath()
    ctx:rect(0, 0, 1, 1)
    ctx:clip()
    ctx:rotate(math.pi / 6)
    fails(function() ctx:clip() end)
    ctx:restore()
    local gradient = ctx:createLinearGradient(70, 0, 100, 0)
    gradient:addColorStop(0, "#ff0000")
    gradient:addColorStop(1, "#0000ff")
    ctx.fillStyle = gradient
    ctx:fillRoundRect(70.5, 10.25, 30, 20, 6)
    ctx.strokeStyle = "#ffff00"
    ctx.lineWidth = 3
    ctx.lineCap = "round"
    ctx:beginPath()
    ctx:moveTo(10, 60)
    ctx:bezierCurveTo(30, 40, 50, 80, 70, 60)
    ctx:stroke()
    ctx.fillStyle = "#00ffff"
    ctx:fillPolygon({100, 60, 130, 60, 115, 90})
    ctx.strokeStyle = "#ff8000"
    ctx.lineCap = "butt"
    ctx:strokeArc(150, 40, 16, 0, math.pi * 1.5)
    fails(function() ctx:fillRect(0 / 0, 0, 1, 1) end)
    ctx.font = "24px sans-serif"
    ctx.fillStyle = "#ffffff"
    ctx.textAlign = "center"
    ctx.textBaseline = "middle"
    local w, h = ctx:measureTextBox("TEST")
    assert(w > 0 and h > 0 and ctx:measureText("TEST").width == w)
    ctx:fillText("TEST", info.width / 2, info.height / 2)
    assert(screen:endFrame())
    time.sleep_ms(30)
    -- Partial updates must retain both the source stride and previous pixels.
    screen:beginFrame()
    ctx:fillRect(60, 10, 3, 5)
    assert(screen:endFrame())
    time.sleep_ms(30)
    screen:beginFrame()
    assert(not screen:endFrame())
    screen:beginFrame()
    fails(function() ctx:drawImage({}, 0, 0) end)
    local layer <close> = display.OffscreenCanvas(8, 8)
    local layer_ctx = layer:getContext("2d")
    layer_ctx.fillStyle = "#00ff00"
    layer_ctx:fillRect(0, 0, 8, 8)
    ctx:drawImage(layer, 0.5, 0.5, 16, 16)
    ctx:save()
    ctx:translate(40, 40)
    ctx:rotate(math.pi / 4)
    ctx:drawImage(layer, -4, -4)
    ctx:restore()
    assert(screen:endFrame())
    for event in screen:events() do assert(type(event.type) == "string") end
    screen:close()
    screen:close()
    fails(function() screen:info() end)
end
-- Runtime cleanup owns resources even when Lua drops all references.
assert(display.open())
print("DISPLAY_CONTRACT_OK")
