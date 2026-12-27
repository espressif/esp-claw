local display = require("display")
local system = require("system")
local time = require("time")

local options = type(args) == "table" and args or {}

local function integer_option(name, default, minimum, maximum)
    local value = math.tointeger(options[name] or default)
    assert(value and value >= minimum and value <= maximum,
           string.format("%s must be an integer in [%d, %d]", name, minimum, maximum))
    return value
end

local repeats = integer_option("repeats", 3, 1, 7)
local warmup_iterations = integer_option("warmup_iterations", 3, 1, 20)
local frame_iterations = integer_option("frame_iterations", 24, 4, 200)
local raster_iterations = integer_option("raster_iterations", 800, 100, 10000)
local label = tostring(options.label or "unspecified")
local backend_name = "refactored"

local active = nil
local ctx = nil
local info = nil
local profiling = false
local TEXT_COLOR = 0xFFF0F4F8
local scene_clear_options = { clear = 0xFF101820 }
local even_clear_options = { clear = 0xFF182840 }
local odd_clear_options = { clear = 0xFF301828 }
local full_present_options = { full = true }
local cost_categories = { "clear", "shape", "path", "shadow", "text", "image", "mesh", "other" }

local function now_us()
    return math.floor(time.millis() * 1000)
end

local function heap_snapshot()
    local memory = system.memory()
    return { sram = memory.internal.free, psram = memory.psram and memory.psram.free or 0 }
end

local function open_display()
    active = assert(display.open())
    ctx = active:getContext("2d")
    info = active:info()
end

local function close_display()
    if active == nil then return end
    if profiling then
        active:profile(false)
        profiling = false
    end
    active:close()
    active = nil
    ctx = nil
    info = nil
end

local function present_frame(full)
    if full then active:endFrame(full_present_options) else active:endFrame() end
end

local function summarize(values)
    table.sort(values)
    local median = values[(#values + 1) // 2]
    return median, values[1], values[#values]
end

local function emit_result(kind, name, buffers, iterations, values, pixels_per_iteration)
    local median, minimum, maximum = summarize(values)
    median = math.max(median, 1)
    local us_per_operation = math.floor(median / iterations + 0.5)
    local operations_per_second = math.floor(iterations / median * 1000000 + 0.5)
    local pixels_per_second = pixels_per_iteration and math.floor(iterations * pixels_per_iteration / median * 1000000 + 0.5) or 0
    print(string.format("DISPLAY_BENCH|result|label=%s|backend=%s|kind=%s|case=%s|buffers=%d|iterations=%d|median_us=%d|min_us=%d|max_us=%d|us_per_op=%d|ops_per_s=%d|pixels_per_s=%d",
        label, backend_name, kind, name, buffers, iterations, median, minimum, maximum,
        us_per_operation, operations_per_second, pixels_per_second))
end

local function run_frame_case(name, buffers, iterations, pixels_per_iteration, render)
    local function workload(count)
        local started = now_us()
        for iteration = 1, count do render(iteration) end
        return now_us() - started
    end

    workload(warmup_iterations)
    local values = {}
    for repeat_index = 1, repeats do values[repeat_index] = workload(iterations) end
    emit_result("frame", name, buffers, iterations, values, pixels_per_iteration)
end

local function run_raster_case(name, buffers, iterations, render)
    -- Exclude display transfer time to isolate raster and binding cost.
    local function workload(count)
        active:beginFrame(scene_clear_options)
        local started = now_us()
        for iteration = 1, count do render(iteration) end
        local elapsed = now_us() - started
        present_frame(true)
        return elapsed
    end

    workload(math.min(iterations, 40))
    local values = {}
    for repeat_index = 1, repeats do values[repeat_index] = workload(iterations) end
    emit_result("raster", name, buffers, iterations, values, nil)
end

local function emit_profile(name, buffers, iterations, render)
    local draw_total, present_total, sync_total, submitted_total = 0, 0, 0, 0
    local cost_totals = {}
    for _, category in ipairs(cost_categories) do cost_totals[category] = 0 end
    active:profile(true)
    profiling = true
    for iteration = 1, iterations do
        render(iteration)
        local stats = active:stats()
        draw_total = draw_total + stats.drawUs
        present_total = present_total + stats.presentUs
        sync_total = sync_total + stats.syncUs
        submitted_total = submitted_total + stats.submittedBytes
        for _, category in ipairs(cost_categories) do
            local cost = stats.cost and stats.cost[category]
            if cost then cost_totals[category] = cost_totals[category] + cost.us end
        end
    end
    active:profile(false)
    profiling = false
    local fields = { string.format("DISPLAY_BENCH|profile|label=%s|case=%s|buffers=%d|iterations=%d|draw_us_avg=%d|present_us_avg=%d|sync_us_avg=%d|submitted_bytes_avg=%d",
        label, name, buffers, iterations, draw_total // iterations, present_total // iterations,
        sync_total // iterations, submitted_total // iterations) }
    for _, category in ipairs(cost_categories) do
        fields[#fields + 1] = string.format("%s_us_avg=%d", category, cost_totals[category] // iterations)
    end
    print(table.concat(fields, "|"))
end

local function run_suite()
    collectgarbage("collect")
    local heap_before = heap_snapshot()
    local open_started = now_us()
    open_display()
    local open_elapsed = now_us() - open_started
    local buffers = info.buffers
    -- Include lazy framebuffer allocation in ready time and memory usage.
    active:beginFrame(scene_clear_options)
    present_frame(true)
    local ready_elapsed = now_us() - open_started
    collectgarbage("collect")
    local heap_open = heap_snapshot()
    local width, height = info.width, info.height
    local tile = math.min(64, width, height)
    local scene_iterations = math.max(4, frame_iterations // 2)

    print(string.format("DISPLAY_BENCH|memory|label=%s|backend=%s|buffers=%d|width=%d|height=%d|format=%s|fb_bytes=%d|open_us=%d|ready_us=%d|sram_used=%d|psram_used=%d",
        label, backend_name, buffers, width, height, info.format, info.framebufferBytes,
        open_elapsed, ready_elapsed, heap_before.sram - heap_open.sram, heap_before.psram - heap_open.psram))

    local x_range, y_range = math.max(1, width - tile + 1), math.max(1, height - tile + 1)
    run_frame_case("fillRect_partial_64", buffers, frame_iterations, tile * tile, function(iteration)
        active:beginFrame()
        local x = (iteration * 37) % x_range
        local y = (iteration * 53) % y_range
        ctx.fillStyle = iteration % 2 == 0 and 0xFF2060A0 or 0xFF70B030
        ctx:fillRect(x, y, tile, tile)
        present_frame(false)
    end)

    local scatter = math.min(32, width // 3, height // 3)
    run_frame_case("fillRect_scattered_2x32", buffers, frame_iterations, scatter * scatter * 2, function(iteration)
        active:beginFrame()
        ctx.fillStyle = iteration % 2 == 0 and 0xFF8040C0 or 0xFF30A080
        ctx:fillRect(0, 0, scatter, scatter)
        ctx:fillRect(width - scatter, height - scatter, scatter, scatter)
        present_frame(false)
    end)

    run_frame_case("beginFrame_clear", buffers, frame_iterations, width * height, function(iteration)
        active:beginFrame(iteration % 2 == 0 and even_clear_options or odd_clear_options)
        present_frame(true)
    end)

    ctx.font = "16px sans-serif"
    ctx.textAlign = "left"
    ctx.textBaseline = "top"
    ctx.strokeStyle = 0xFF80D0F0
    local function render_complex_scene(iteration)
        active:beginFrame(scene_clear_options)
        for index = 1, 20 do
            local x = (index * 29 + iteration * 7) % math.max(1, width)
            local y = (index * 43 + iteration * 11) % math.max(1, height)
            ctx.fillStyle = index % 2 == 0 and 0xFF2878B8 or 0xFFD06030
            ctx:fillRect(x - 8, y - 6, 24, 18)
            ctx:line(width // 2, height // 2, x, y)
            ctx.fillStyle = 0xFF50C070
            ctx:fillCircle(x, y, 6)
        end
        ctx.fillStyle = TEXT_COLOR
        ctx:fillText("Display benchmark 0123456789", 8, 8)
        present_frame(true)
    end
    run_frame_case("complex_scene", buffers, scene_iterations, width * height, render_complex_scene)
    emit_profile("complex_scene", buffers, scene_iterations, render_complex_scene)

    local shape_iterations = math.max(50, raster_iterations // 4)
    local function spot(iteration, kx, ky)
        return (iteration * kx) % math.max(1, width), (iteration * ky) % math.max(1, height)
    end
    local function raster(name, iterations, draw)
        run_raster_case(name, buffers, iterations, draw)
    end
    local function placed(name, iterations, kx, ky, draw)
        raster(name, iterations, function(i) draw(spot(i, kx, ky)) end)
    end
    local function moved(name, draw)
        raster(name, shape_iterations, function(i)
            ctx:save()
            ctx:translate(spot(i, 19, 23))
            draw()
            ctx:restore()
        end)
    end
    local function sweep(name, iterations)
        raster(name, iterations, function(i)
            ctx:line(0, (i * 13) % math.max(1, height), width - 1, (i * 47) % math.max(1, height))
        end)
    end

    ctx.fillStyle = 0xFF4080C0
    placed("fillRect", raster_iterations, 17, 31, function(x, y) ctx:fillRect(x, y, 12, 12) end)
    ctx.strokeStyle = 0xFFF0A040
    sweep("line", raster_iterations)
    ctx.fillStyle = 0xFF40C080
    placed("fillCircle", raster_iterations, 19, 23, function(x, y) ctx:fillCircle(x, y, 8) end)
    ctx.strokeStyle = 0xFFD08040
    placed("strokeRect", raster_iterations, 17, 31, function(x, y) ctx:strokeRect(x + 0.5, y + 0.5, 23, 17) end)
    ctx.strokeStyle = 0xFF70C0E0
    placed("strokeCircle", raster_iterations, 19, 23, function(x, y) ctx:strokeCircle(x, y, 11.5) end)
    ctx.strokeStyle = 0xFFE0A050
    local arc_start, arc_end = math.rad(25), math.rad(300)
    placed("strokeArc", shape_iterations, 19, 23, function(x, y) ctx:strokeArc(x, y, 16, arc_start, arc_end) end)
    ctx.fillStyle = 0xFF7060D0
    placed("fillRoundRect", shape_iterations, 17, 29, function(x, y) ctx:fillRoundRect(x, y, 30, 22, 6) end)
    ctx.fillStyle = 0xFF40B080
    placed("fillTriangle", shape_iterations, 13, 31, function(x, y) ctx:fillTriangle(x, y, x + 24, y + 5, x + 9, y + 22) end)
    ctx.strokeStyle = 0xFFF0A040
    ctx.lineWidth = 4
    ctx.lineCap = "round"
    sweep("line_4px_round", shape_iterations)
    local gradient = ctx:createLinearGradient(0, 0, 48, 32)
    gradient:addColorStop(0, "#ff4060")
    gradient:addColorStop(1, "#4060ff")
    ctx.fillStyle = gradient
    moved("fillRect_gradient", function() ctx:fillRect(0, 0, 48, 32) end)
    ctx.fillStyle = 0x80FF8040
    placed("fillRect_translucent_64", shape_iterations, 17, 29, function(x, y) ctx:fillRect(x, y, 64, 64) end)
    local star = {}
    for i = 0, 9 do
        local a, r = -math.pi / 2 + i * math.pi / 5, i % 2 == 0 and 16 or 7
        star[i * 2 + 1], star[i * 2 + 2] = r * math.cos(a), r * math.sin(a)
    end
    ctx.fillStyle = 0xFFE0C040
    moved("fillPolygon_star", function() ctx:fillPolygon(star) end)
    local curve = display.Path2D()
    curve:moveTo(0, 20)
    curve:bezierCurveTo(10, -10, 30, 40, 40, 10)
    ctx.strokeStyle = 0xFF60E0A0
    ctx.lineWidth = 3
    moved("stroke", function() ctx:stroke(curve) end)

    ctx.fillStyle = TEXT_COLOR
    raster("fillText", shape_iterations, function(i)
        ctx:fillText("Display 0123456789", (i * 11) % math.max(1, width), (i * 17) % math.max(1, height - 16))
    end)
    local pixel = info.format == "rgb565" and string.char(0x1f, 0x7c) or string.char(0x78, 0x84, 0xf0)
    local pixel_block = string.rep(pixel, 16 * 16)
    local pixel_options = { width = 16, height = 16, format = info.format }
    placed("blit_16", shape_iterations, 29, 37, function(x, y) ctx:blit(x, y, pixel_block, pixel_options) end)

    close_display()
    collectgarbage("collect")
    local heap_after = heap_snapshot()
    print(string.format("DISPLAY_BENCH|memory_after_close|label=%s|backend=%s|buffers=%d|sram_delta=%d|psram_delta=%d",
        label, backend_name, buffers, heap_before.sram - heap_after.sram, heap_before.psram - heap_after.psram))
end

print(string.format("DISPLAY_BENCH|begin|schema=2|label=%s|backend=%s|repeats=%d|warmup=%d|frame_iterations=%d|raster_iterations=%d",
    label, backend_name, repeats, warmup_iterations, frame_iterations, raster_iterations))

local ok, err = xpcall(run_suite, tostring)

if not ok then
    pcall(close_display)
    print(string.format("DISPLAY_BENCH|error|label=%s|backend=%s|message=%s", label, backend_name, tostring(err):gsub("[\r\n]+", " ")))
    error(err, 0)
end

print(string.format("DISPLAY_BENCH|end|schema=2|label=%s|backend=%s|status=PASS", label, backend_name))
