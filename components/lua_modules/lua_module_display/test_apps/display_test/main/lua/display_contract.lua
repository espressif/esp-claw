local display = require("display")
local system = require("system")
local time = require("time")
local options = type(args) == "table" and args or {}
local checks = 0

local function rejects(fn, ...)
    local ok, err = pcall(fn, ...)
    assert(not ok, "expected an error")
    checks = checks + 1
    return tostring(err)
end

local function set(target, key, value)
    target[key] = value
end

-- The display service starts on the first open, so an idle screen is "available" or "not_started".
local function idle()
    local state = display.status().state
    return state == "available" or state == "not_started"
end

local function open()
    return assert(display.open())
end

rejects(display.open, {})
rejects(display.OffscreenCanvas, 0, 4)
-- Misspelled keys and names from earlier versions of the API raise errors that name the fix.
assert(rejects(display.OffscreenCanvas, 2, 2, { "rgb565" }):find("named fields", 1, true))
assert(rejects(display.OffscreenCanvas, 2, 2, { formats = "rgb565" }):find("(did you mean 'format'?)", 1, true))

-- Context state: Canvas defaults, parsing on assignment, and save/restore without a frame.
do
    local layer <close> = display.OffscreenCanvas(8, 4)
    assert(layer.width == 8 and layer.height == 4)
    local ctx = layer:getContext("2d")
    assert(layer:getContext("2d") == ctx and ctx.canvas == layer, "one context per canvas")
    rejects(layer.getContext, layer, "webgl")
    assert(ctx.fillStyle == "#000000" and ctx.strokeStyle == "#000000")
    assert(ctx.lineWidth == 1 and ctx.lineCap == "butt" and ctx.lineJoin == "miter")
    assert(ctx.globalAlpha == 1 and ctx.imageSmoothingEnabled == true)
    assert(ctx.font == "10px sans-serif" and ctx.textAlign == "start" and ctx.textBaseline == "alphabetic")

    for value, expected in pairs({
        ["#F80"] = "#ff8800", ["#ff880080"] = "rgba(255, 136, 0, 0.5)", ["rgb(1, 2, 3)"] = "#010203",
        ["rgba(10%, 0, 0, 0.25)"] = "rgba(26, 0, 0, 0.25)", ["rgb(1 2 3 / 50%)"] = "rgba(1, 2, 3, 0.5)",
        ["Orange"] = "#ffa500", ["transparent"] = "rgba(0, 0, 0, 0)", [0x80FF0000] = "rgba(255, 0, 0, 0.5)",
    }) do
        ctx.fillStyle = value
        assert(ctx.fillStyle == expected, tostring(value) .. " read back as " .. ctx.fillStyle)
    end
    for _, bad in ipairs({ "#12", "rgb(1, 2)", "hsl(0, 0%, 0%)", "chartreuse", {} }) do
        rejects(set, ctx, "fillStyle", bad)
    end
    rejects(set, ctx, "lineWidth", 0)
    rejects(set, ctx, "lineCap", "pointy")
    rejects(set, ctx, "globalAlpha", 1.5)
    rejects(set, ctx, "textBaseline", "center")
    rejects(set, ctx, "font", "sans-serif")
    rejects(set, ctx, "canvas", layer)
    ctx.font = "bold 16px sans-serif"
    assert(ctx.font == "16px sans-serif", "style words are ignored: " .. ctx.font)
    assert(rejects(set, ctx, "fill_style", "#fff"):find("(use 'fillStyle')", 1, true))
    assert(rejects(set, ctx, "colr", "#fff"):find("unknown property 'colr'", 1, true))
    assert(rejects(function() return ctx.fill_rect end):find("(use 'fillRect')", 1, true))
    assert(rejects(function() return ctx.sprite end):find("(use 'drawImage')", 1, true))

    local gradient = ctx:createLinearGradient(0, 0, 8, 0)
    ctx.fillStyle = "#ff0000"
    ctx.lineWidth = 3
    ctx:save()
    ctx.fillStyle = gradient
    ctx.lineWidth = 5
    ctx.font = "12px sans-serif"
    assert(ctx.fillStyle == gradient, "gradients read back as the same object")
    ctx:restore()
    assert(ctx.fillStyle == "#ff0000" and ctx.lineWidth == 3 and ctx.font == "16px sans-serif")
    ctx:restore() -- an empty stack ignores restore(), as in HTML Canvas
    local depth = 0
    while pcall(ctx.save, ctx) and depth < 64 do depth = depth + 1 end
    assert(depth == 8, "state stack depth: " .. depth)
    for _ = 1, depth do ctx:restore() end

    ctx:translate(2, 1)
    ctx:scale(2)
    local a, b, c, d, e, f = ctx:getTransform()
    assert(a == 2 and b == 0 and c == 0 and d == 2 and e == 2 and f == 1)
    local ux, uy = ctx:toUser(6, 5)
    assert(ux == 2 and uy == 2, "toUser inverts the transform")
    ctx:setTransform(1, 0, 0, 1, 3, 4)
    ctx:transform(2, 0, 0, 2, 1, 1)
    a, b, c, d, e, f = ctx:getTransform()
    assert(a == 2 and d == 2 and e == 4 and f == 5)
    ctx:resetTransform()
    rejects(ctx.scale, ctx, "2")
    rejects(ctx.rotate, ctx, 0 / 0)

    rejects(ctx.createRadialGradient, ctx, 0, 0, 1, 0, 0, 4)
    rejects(ctx.createRadialGradient, ctx, 0, 0, 0, 1, 0, 4)
    rejects(gradient.addColorStop, gradient, 1.5, "#fff")
    rejects(gradient.addColorStop, gradient, 0, "nope")
    for i = 1, 8 do gradient:addColorStop((i - 1) / 7, i % 2 == 0 and "#fff" or "#000") end
    rejects(gradient.addColorStop, gradient, 1, "#fff")

    rejects(ctx.fillPolygon, ctx, { 0, 0, 1, 1 })
    rejects(ctx.fill, ctx, "evenodd")
    rejects(ctx.drawImage, ctx, layer, 0, 0)
    local path = display.Path2D()
    path:arc(2, 2, 1, 0, math.pi, true)
    rejects(path.arc, path, 0, 0, -1, 0, 1)
    rejects(path.roundRect, path, 0, 0, 4, 4, { 1, 2 })
    ctx:beginPath()
    ctx:arc(2, 2, 1, 0, math.pi)
    rejects(ctx.clip, ctx)
    ctx:beginPath()
    ctx:rect(0, 0, 2, 2)
    ctx:rect(2, 0, 2, 2)
    rejects(ctx.clip, ctx)
end
assert(idle(), "idle status: " .. display.status().state)

do
    local screen <close> = open()
    local ctx = screen:getContext("2d")
    local info = screen:info()
    assert(info.width >= 16 and info.height >= 16)
    assert(screen.width == info.width and screen.height == info.height)
    assert(info.format == "rgb565" or info.format == "rgb888")
    local bytes_per_pixel = info.format == "rgb565" and 2 or 3
    assert(type(info.touch) == "boolean")
    if info.framebufferBytes == 0 then
        assert(info.buffers >= 2) -- drawing into the panel's own switchable framebuffers
    else
        assert(info.buffers == 1 or info.buffers == 2)
        assert(info.framebufferBytes == info.width * info.height * bytes_per_pixel * info.buffers)
    end
    local status = display.status()
    assert(status.state == "busy" and type(status.job_id) == "string")
    local again, err = display.open()
    assert(again == nil and err.code == "busy", "second open must report busy")
    assert(rejects(function() return screen.begin end):find("(use 'beginFrame')", 1, true))
    rejects(screen.endFrame, screen)
    assert(rejects(ctx.fillRect, ctx, 0, 0, 1, 1):find("beginFrame", 1, true))
    rejects(ctx.save, ctx)
    assert(rejects(screen.beginFrame, screen, { color = 0xFF000000 }):find("(use 'clear')", 1, true))

    local dt, redraw = screen:beginFrame({ clear = "black" })
    assert(dt == 0 and type(redraw) == "boolean", "first frame reports no elapsed time")
    rejects(screen.beginFrame, screen)
    rejects(ctx.fillRect, ctx, 0 / 0, 0, 1, 1)
    rejects(ctx.fillRect, ctx, 0, 0, 1)
    assert(screen:endFrame())
    assert(screen:stats().dirtyPixels == info.width * info.height)

    -- Each frame starts with an empty state stack and current path; styles persist.
    ctx.fillStyle = "#ffffff"
    dt = screen:beginFrame()
    assert(math.type(dt) == "integer" and dt >= 0)
    ctx:save()
    ctx:translate(100, 100)
    ctx:moveTo(0, 0)
    ctx:lineTo(4, 0)
    ctx:lineTo(0, 4)
    assert(screen:endFrame() == false)
    screen:beginFrame()
    ctx:restore()
    assert(ctx:getTransform() == 1 and select(5, ctx:getTransform()) == 0, "a new frame resets the transform")
    ctx:fill()
    screen:endFrame()
    assert(screen:stats().dirtyPixels == 0, "the current path survived the frame")

    screen:beginFrame()
    ctx.fillStyle = "rgba(1, 2, 3, 0)"
    ctx:fillRect(0, 0, 2, 2)
    ctx.fillStyle = "#ffffff"
    ctx.globalAlpha = 0
    ctx:fillRect(0, 0, 2, 2)
    ctx.globalAlpha = 1
    assert(not screen:endFrame(), "transparent draw submitted pixels")
    assert(screen:stats().dirtyPixels == 0)

    screen:beginFrame()
    ctx.fillStyle = 0x80FF0000
    ctx:fillRect(-2, -2, 4, 4)
    assert(screen:endFrame())
    assert(screen:stats().dirtyPixels == 4, "negative clipping dirty area")

    screen:beginFrame()
    ctx.fillStyle = "white"
    ctx:fillRect(0, 0, 2, 2)
    ctx:fillRect(info.width, info.height, -2, -2)
    assert(screen:endFrame())
    assert(screen:stats().dirtyPixels == 8, "separate dirty regions were expanded")

    screen:beginFrame()
    ctx.fillStyle = "#00ff00"
    ctx:fillRect(0.5, 0.5, 1, 1)
    ctx.fillStyle = "#ffffff"
    assert(screen:endFrame())
    assert(screen:stats().dirtyPixels == 4, "fractional rect dirty area")

    -- Strokes are centered on the outline, as in HTML Canvas.
    screen:beginFrame()
    ctx.strokeStyle = "#00ff00"
    ctx.lineWidth = 2
    ctx:strokeRect(2, 2, 4, 4)
    assert(screen:endFrame())
    assert(screen:stats().dirtyPixels == 36, "centered strokeRect dirty area")
    screen:beginFrame()
    ctx:strokeCircle(8, 8, 3)
    assert(screen:endFrame())
    -- Outer radius 4 plus the circle's 1 px antialiasing margin; an inner stroke would cover 8x8.
    assert(screen:stats().dirtyPixels == 100, "centered strokeCircle dirty area")
    screen:beginFrame()
    ctx.lineJoin = "bevel"
    ctx:strokeRect(2, 2, 4, 4)
    ctx.lineJoin = "round"
    ctx:strokeRect(8, 2, 4, 0)
    ctx.lineJoin = "miter"
    ctx.lineWidth = 1
    assert(screen:endFrame())

    screen:beginFrame()
    ctx:clearRect(0, 0, 2, 2)
    assert(screen:endFrame())
    assert(screen:stats().dirtyPixels == 4, "clearRect dirty area")

    local gradient = ctx:createLinearGradient(0, 0, 2, 0)
    gradient:addColorStop(0, "#ff0000")
    gradient:addColorStop(1, 0xFF0000FF)
    local path = display.Path2D()
    path:moveTo(0, 0)
    path:lineTo(1, 0)
    path:quadraticCurveTo(2, 0, 2, 1)
    path:bezierCurveTo(2, 2, 1, 2, 0, 2)
    path:arc(1, 1, 1, 0, math.pi / 2)
    path:closePath()
    screen:beginFrame()
    ctx.fillStyle = gradient
    ctx:fillRect(0, 0, 2, 2)
    ctx.globalAlpha = 0.5
    ctx:fillPolygon({ 0, 0, 2, 0, 2, 2, 1, 1, 0, 2 })
    ctx.globalAlpha = 1
    ctx.fillStyle = "#ffffff"
    ctx:fill(path)
    ctx:stroke(path)
    assert(screen:endFrame())
    assert(screen:stats().dirtyPixels == 9, "vector drawing dirty area")

    screen:beginFrame()
    local empty = ctx:createRadialGradient(4, 4, 0, 4, 4, 2)
    ctx.fillStyle = empty
    ctx:fillRect(0, 0, 4, 4)
    ctx.fillStyle = "#ffffff"
    assert(not screen:endFrame(), "a gradient without color stops paints nothing")

    screen:beginFrame()
    ctx:beginPath()
    ctx:rect(4, 4, 2, 2)
    ctx:roundRect(8, 4, 4, 4, 1)
    ctx:moveTo(0, 8)
    ctx:arc(2, 10, 2, 0, math.pi, true)
    ctx:fill()
    ctx:strokeArc(12, 12, 2, 0, math.pi)
    ctx:line(0, 14, 4, 14)
    ctx:fillCircle(12, 12, 1)
    ctx:fillTriangle(0, 0, 3, 0, 0, 3)
    ctx:fillRoundRect(4, 10, 4, 4, 1)
    ctx:strokeRoundRect(4, 10, 4, 4, 1)
    assert(screen:endFrame())

    screen:beginFrame()
    ctx:save()
    ctx:translate(1, 1)
    ctx:beginPath()
    ctx:rect(0, 0, 2, 2)
    ctx:clip()
    ctx.fillStyle = "rgba(0, 255, 0, 0.5)"
    ctx:fillRect(-100, -100, 200, 200)
    ctx:restore()
    assert(ctx.fillStyle == "#ffffff", "restore() brings back the fill style")
    assert(screen:endFrame())
    assert(screen:stats().dirtyPixels == 4, "translated clip dirty area")

    screen:beginFrame()
    ctx:beginPath()
    ctx:clip()
    ctx:fillRect(0, 0, 4, 4)
    assert(not screen:endFrame(), "an empty clip path hides everything")

    screen:beginFrame()
    ctx:translate(1, 1)
    ctx:scale(2)
    ctx:fillRect(1, 1, 2, 1)
    assert(screen:endFrame())
    assert(screen:stats().dirtyPixels == 8, "scaled drawing dirty area")

    -- Only a clockwise turn of the 4x1 device rectangle lands inside the clip. Quarter turns keep
    -- rectangles axis-aligned, so clearRect and clip still apply; other angles are refused.
    screen:beginFrame()
    ctx:beginPath()
    ctx:rect(0, 0, 4, 4)
    ctx:clip()
    ctx:translate(4, 0)
    ctx:rotate(math.pi / 2)
    ctx:scale(2, 1)
    ctx:fillRect(0, 0, 2, 1)
    rejects(ctx.fillShadow, ctx, 0, 0, 1, 1, 0, 2)
    ctx:clearRect(0, 0, 1, 1)
    ctx:beginPath()
    ctx:rect(0, 0, 1, 1)
    ctx:clip()
    ctx:fillRect(-10, -10, 30, 30)
    ctx:rotate(math.pi / 6)
    rejects(ctx.clearRect, ctx, 0, 0, 1, 1)
    assert(screen:endFrame())
    assert(screen:stats().dirtyPixels == 4, "rotated drawing dirty area")

    screen:beginFrame()
    assert(screen:endFrame({ full = true }))
    local stats = screen:stats()
    assert(stats.dirtyPixels == info.width * info.height and stats.dirtyRects == 1)
    -- A panel that lends its framebuffers switches to the drawn one instead of copying pixels.
    assert(stats.submittedBytes == (info.framebufferBytes == 0 and 0 or stats.dirtyPixels * bytes_per_pixel))
    assert(stats.drawUs >= stats.syncUs and stats.presentUs >= 0)
    assert(stats.framebufferBytes == info.framebufferBytes)
    screen:beginFrame()
    assert(not screen:endFrame(), "empty frame submitted pixels")

    -- With two framebuffers of its own, the screen sends only the pixels that differ from the panel image.
    if info.framebufferBytes > 0 and info.buffers == 2 then
        ctx.fillStyle = "#00ff00"
        for _ = 1, 2 do
            screen:beginFrame({ clear = "#000000" })
            ctx:fillRect(4, 4, 8, 8)
            screen:endFrame()
        end
        local repeated = screen:stats()
        assert(repeated.submittedBytes == 0 and repeated.dirtyPixels == info.width * info.height)
        screen:beginFrame({ clear = "#000000" })
        ctx:fillRect(4, 4, 8, 8)
        ctx.fillStyle = "#ffffff"
        ctx:fillRect(0, 0, 2, 2)
        assert(screen:endFrame())
        assert(screen:stats().submittedBytes == 4 * bytes_per_pixel, "unchanged pixels were submitted")
    end

    -- Draw cost is reported only while profiling, per primitive category, including offscreen draws.
    assert(screen:stats().cost == nil)
    screen:profile(true)
    local layer <close> = display.OffscreenCanvas(4, 4)
    local layer_ctx = layer:getContext("2d")
    screen:beginFrame()
    ctx:fillRect(0, 0, 2, 2)
    layer_ctx:fillCircle(2, 2, 1)
    ctx:fillText("A", 0, 0)
    ctx:drawImage(layer, 0, 0)
    assert(screen:endFrame())
    local cost = screen:stats().cost
    assert(cost.shape.calls == 2 and cost.text.calls == 1 and cost.image.calls == 1 and cost.mesh == nil)
    assert(math.type(cost.shape.us) == "integer" and math.type(cost.other.us) == "integer")
    screen:profile(false)
    assert(screen:stats().cost == nil)

    -- Nothing touched the panel, so input is empty whether or not it has touch.
    assert(screen:poll() == nil)
    local started = time.millis()
    assert(screen:poll(30) == nil)
    assert(time.millis() - started >= 20, "poll must wait for its timeout")
    for _ in screen:events() do error("unexpected input event") end
    rejects(screen.poll, screen, -1)

    screen:close()
    screen:close()
    assert(rejects(screen.info, screen):find("closed", 1, true))
    rejects(screen.beginFrame, screen)
    rejects(screen.poll, screen)
    rejects(ctx.fillRect, ctx, 0, 0, 1, 1)
    assert(idle())
    print(string.format("[display_contract] buffers=%d frame_bytes=%d checks=%d", info.buffers, stats.framebufferBytes,
        checks))
end

-- Text: metrics, baselines, and box layout with wrapping, line limits, ellipsis and size clamping.
do
    local screen <close> = open()
    local ctx = screen:getContext("2d")
    ctx.font = "16px sans-serif"
    local metrics = ctx:measureText("Ag")
    assert(metrics.width > 0 and metrics.fontBoundingBoxAscent > 0 and metrics.fontBoundingBoxDescent >= 0)
    local line = metrics.fontBoundingBoxAscent + metrics.fontBoundingBoxDescent
    assert(select(2, ctx:measureTextBox("Ag")) == line, "one box line is one font line")
    assert(ctx:measureText("").width == 0)
    local line_height = 20
    local width, height = ctx:measureTextBox("one two three four five",
        { maxWidth = 60, wrap = true, lineHeight = line_height })
    assert(width > 0 and width <= 60, "wrapped line exceeds maxWidth: " .. width)
    assert(height % line_height == 0 and height >= 2 * line_height, "text did not wrap: " .. height)
    width, height = ctx:measureTextBox("one two three four five",
        { maxWidth = 60, wrap = true, maxLines = 1, ellipsis = true, lineHeight = line_height })
    assert(width <= 60 and height == line_height, "maxLines must cut to one line")
    width, height = ctx:measureTextBox("one\ntwo\nthree", { lineHeight = line_height })
    assert(height == 3 * line_height, "newlines start new lines")
    ctx.font = "16px sans-serif"
    local plain = ctx:measureText("Clamp").width
    ctx.font = "1000px sans-serif"
    local huge = ctx:measureText("Clamp").width
    ctx.font = "64px sans-serif"
    assert(huge == ctx:measureText("Clamp").width, "sizes clamp to the font range")
    ctx.font = "1px sans-serif"
    assert(ctx:measureText("Clamp").width < plain)
    rejects(ctx.measureTextBox, ctx, "x", { maxWidth = -1 })
    rejects(ctx.measureTextBox, ctx, "x", { max_width = 10 })
    rejects(ctx.fillText, ctx, "x", 0, 0, 10)
    local missing, err = display.loadFont("missing", "/no/such/font.dfn")
    assert(missing == nil and err.code == "not_found")
    ctx.font = "12px missing, sans-serif"
    assert(ctx.font == "12px sans-serif", "unknown families fall back to the built-in font")

    screen:beginFrame({ clear = "#000000" })
    ctx.fillStyle = "#ffffff"
    rejects(function()
        ctx.fillStyle = ctx:createLinearGradient(0, 0, 1, 0)
        ctx:fillText("x", 0, 0)
    end)
    ctx.fillStyle = "#ffffff"
    for _, align in ipairs({ "start", "end", "left", "center", "right" }) do
        for _, baseline in ipairs({ "top", "middle", "alphabetic", "bottom" }) do
            ctx.textAlign = align
            ctx.textBaseline = baseline
            ctx:fillText("Ag", screen.width // 2, screen.height // 2)
            ctx:fillTextBox("Ag", screen.width // 2, screen.height // 2, { maxWidth = 40 })
        end
    end
    assert(screen:endFrame(), "aligned text drew nothing")
end

-- Scope errors must release the screen before the next open.
rejects(function()
    local screen <close> = open()
    screen:beginFrame()
    error("intentional scope failure")
end)

local function free_heap()
    local memory = system.memory()
    return memory.internal.free + (memory.psram and memory.psram.free or 0)
end

collectgarbage("collect")
local before = free_heap()
local cycles = math.tointeger(options.cycles or 100)
assert(cycles and cycles > 0 and cycles <= 1000)
for i = 1, cycles do
    do
        local screen <close> = open()
        local ctx = screen:getContext("2d")
        screen:beginFrame({ clear = "#101820" })
        ctx.fillStyle = "#ffffff"
        ctx:fillRect(0, 0, 4, 4)
        ctx.strokeStyle = "#ffffff"
        ctx:beginPath()
        ctx:moveTo(0, 0)
        ctx:lineTo(3, 3)
        ctx:stroke()
        assert(screen:endFrame())
    end
    if i % 10 == 0 then collectgarbage("collect") end
end
collectgarbage("collect")
local after = free_heap()
print(string.format("[display_contract] PASS cycles=%d checks=%d heap_before=%d heap_after=%d delta=%d", cycles, checks,
    before, after, after - before))
