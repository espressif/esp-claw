-- 3D game scene: z-buffered low-poly terrain, a textured cube, a vertex-lit torus and flat-shaded crystals under
-- an orbiting camera with fog, over a cached sky and below a vector-font HUD. Large screens render the scene at
-- a reduced internal resolution (render_scale) and upscale it; the HUD stays sharp. Prints one GAME|3d line.
local display = require("display")
local image = require("image")
local storage = require("storage")
local time = require("time")

local options = type(args) == "table" and args or {}
local duration_ms = math.tointeger(options.duration_ms or 6000) or 6000
local font_path = options.font or "/system/fonts/NotoSansSC-Regular-sub.ttf"
local shot = options.shot ~= false
local GRID, EXTENT, CRYSTALS = 24, 18, 5
local FOG_COLOR = "#a9c6e8"
local LARGE_SCREEN_PIXELS = 400000
local FONT_FAMILY = "game-3d"

local function height_at(x, z)
    return 1.1 * math.sin(x * 0.42) * math.cos(z * 0.36) + 0.5 * math.sin(x * 0.9 + z * 0.7) - 0.6
end

local function terrain_color(y)
    if y < -1.2 then return "#3d7fc4" end
    if y < -0.9 then return "#d9c48c" end
    if y < 0.3 then return "#4fa35a" end
    if y < 0.8 then return "#7d6b5a" end
    return "#f2f4f7"
end

-- Without normals every face is lit flat, giving the terrain a faceted low-poly look.
local function build_terrain()
    local positions, colors, indices = {}, {}, {}
    local step = EXTENT / GRID
    for j = 0, GRID do
        for i = 0, GRID do
            local x, z = -EXTENT / 2 + i * step, -EXTENT / 2 + j * step
            local y = height_at(x, z)
            positions[#positions + 1], positions[#positions + 2], positions[#positions + 3] = x, y, z
            colors[#colors + 1] = terrain_color(y)
        end
    end
    for j = 0, GRID - 1 do
        for i = 0, GRID - 1 do
            local a = j * (GRID + 1) + i + 1
            local b, c = a + 1, a + GRID + 1
            local d = c + 1
            for _, v in ipairs({ a, c, b, b, c, d }) do indices[#indices + 1] = v end
        end
    end
    return display.Mesh({ positions = positions, colors = colors, indices = indices })
end

-- Each face is {normal, u axis, v axis} with u x v = normal so corner order is counter-clockwise outside.
local CUBE_FACES = {
    { { 1, 0, 0 }, { 0, 0, -1 }, { 0, 1, 0 } }, { { -1, 0, 0 }, { 0, 0, 1 }, { 0, 1, 0 } },
    { { 0, 1, 0 }, { 1, 0, 0 }, { 0, 0, -1 } }, { { 0, -1, 0 }, { 1, 0, 0 }, { 0, 0, 1 } },
    { { 0, 0, 1 }, { 1, 0, 0 }, { 0, 1, 0 } }, { { 0, 0, -1 }, { -1, 0, 0 }, { 0, 1, 0 } },
}
local CORNERS = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } }

local function build_cube()
    local positions, normals, uvs, indices = {}, {}, {}, {}
    for f, face in ipairs(CUBE_FACES) do
        local n, u, v = face[1], face[2], face[3]
        for _, corner in ipairs(CORNERS) do
            for k = 1, 3 do
                positions[#positions + 1] = n[k] * 0.5 + (corner[1] - 0.5) * u[k] + (corner[2] - 0.5) * v[k]
                normals[#normals + 1] = n[k]
            end
            uvs[#uvs + 1], uvs[#uvs + 2] = corner[1], 1 - corner[2]
        end
        local base = (f - 1) * 4
        for _, k in ipairs({ 1, 2, 3, 1, 3, 4 }) do indices[#indices + 1] = base + k end
    end
    return display.Mesh({ positions = positions, normals = normals, uvs = uvs, indices = indices })
end

local function build_torus(rings, sides, major, minor)
    local positions, normals, colors, indices = {}, {}, {}, {}
    for j = 0, sides do
        local phi = j / sides * 2 * math.pi
        for i = 0, rings do
            local theta = i / rings * 2 * math.pi
            local ct, st, cp, sp = math.cos(theta), math.sin(theta), math.cos(phi), math.sin(phi)
            local radius = major + minor * cp
            positions[#positions + 1], positions[#positions + 2], positions[#positions + 3] = radius * ct, minor * sp, radius * st
            normals[#normals + 1], normals[#normals + 2], normals[#normals + 3] = cp * ct, sp, cp * st
            local hue = i / rings
            local r = math.floor(255 * (0.5 + 0.5 * math.cos(hue * 6.283)))
            local g = math.floor(255 * (0.5 + 0.5 * math.cos(hue * 6.283 - 2.1)))
            local b = math.floor(255 * (0.5 + 0.5 * math.cos(hue * 6.283 + 2.1)))
            colors[#colors + 1] = 0xFF000000 | (r << 16) | (g << 8) | b
        end
    end
    for j = 0, sides - 1 do
        for i = 0, rings - 1 do
            local a = j * (rings + 1) + i + 1
            local b, c = a + 1, a + rings + 1
            local d = c + 1
            for _, v in ipairs({ a, c, b, b, c, d }) do indices[#indices + 1] = v end
        end
    end
    return display.Mesh({ positions = positions, normals = normals, colors = colors, indices = indices })
end

local function build_crystal()
    local positions = { 0, 1, 0, 0, -1, 0, 1, 0, 0, -1, 0, 0, 0, 0, 1, 0, 0, -1 }
    -- Vertices: 1 top, 2 bottom, 3 +x, 4 -x, 5 +z, 6 -z.
    local indices = { 1, 5, 3, 1, 3, 6, 1, 6, 4, 1, 4, 5, 2, 3, 5, 2, 6, 3, 2, 4, 6, 2, 5, 4 }
    return display.Mesh({ positions = positions, indices = indices })
end

local function build_crate(family)
    local crate = display.OffscreenCanvas(64, 64)
    local ctx = crate:getContext("2d")
    local wood = ctx:createLinearGradient(0, 0, 64, 64)
    wood:addColorStop(0, "#e0a458")
    wood:addColorStop(1, "#9c6127")
    ctx.fillStyle = wood
    ctx:fillRect(0, 0, 64, 64)
    ctx.fillStyle = "#6b3f17"
    for y = 0, 64, 16 do ctx:fillRect(0, y, 64, 2) end
    ctx.strokeStyle = "#5a3412"
    ctx.lineWidth = 5
    ctx:strokeRect(5.5, 5.5, 53, 53)
    ctx:line(6, 6, 58, 58)
    ctx.font = "18px " .. family
    ctx.fillStyle = "#fff6e0"
    ctx.textAlign = "center"
    ctx.textBaseline = "middle"
    ctx:fillText("ESP", 32, 32)
    return crate
end

local screen = assert(display.open())
local info = screen:info()
local render_scale = math.tointeger(options.render_scale) or (info.width * info.height > LARGE_SCREEN_PIXELS and 2 or 1)
local w, h = info.width // render_scale, info.height // render_scale
local hs = info.height / 240
local font = display.loadFont(FONT_FAMILY, font_path)
local family = font and FONT_FAMILY or "sans-serif"

local function bake_panel(pw, ph, radius)
    local pad = math.ceil(12 * hs * 1.5) + 1
    local surface = display.OffscreenCanvas(math.ceil(pw) + pad * 2, math.ceil(ph) + pad * 2)
    local ctx = surface:getContext("2d")
    ctx.fillStyle = "#00000070"
    ctx:fillShadow(pad, pad + 2 * hs, pw, ph, radius, 12 * hs)
    ctx.fillStyle = 0xB40C1222
    ctx:fillRoundRect(pad, pad, pw, ph, radius)
    return surface, pad
end

local ok, err = xpcall(function()
    local ctx = screen:getContext("2d")
    local frame <close> = render_scale > 1 and display.OffscreenCanvas(w, h, { format = info.format }) or nil
    local frame_ctx = frame and frame:getContext("2d") or ctx
    local output_w, output_h = w * render_scale, h * render_scale
    local sky <close> = display.OffscreenCanvas(w, h, { format = info.format })
    local sky_ctx = sky:getContext("2d")
    local sky_gradient = sky_ctx:createLinearGradient(0, 0, 0, h * 0.6)
    sky_gradient:addColorStop(0, "#21407a")
    sky_gradient:addColorStop(0.7, "#7ea4d4")
    sky_gradient:addColorStop(1, FOG_COLOR)
    sky_ctx.fillStyle = sky_gradient
    sky_ctx:fillRect(0, 0, w, h)
    sky_ctx.fillStyle = FOG_COLOR
    sky_ctx:fillRect(0, h * 0.6, w, h * 0.4)
    local depth = display.DepthBuffer(w, h)
    local terrain, cube, torus, crystal = build_terrain(), build_cube(), build_torus(28, 14, 1.0, 0.38), build_crystal()
    local crate <close> = build_crate(family)

    local projection = display.Mat4():perspective(math.rad(55), w / h, 0.1, 40)
    local view, view_proj = display.Mat4(), display.Mat4()
    local cube_model, torus_model, crystal_model = display.Mat4(), display.Mat4(), display.Mat4()
    local cube_spin, torus_tilt, torus_spin = math.rad(50), math.rad(40), math.rad(25)
    local crystal_spin, crystal_phase = math.rad(90), math.rad(30)
    local light = { direction = { 0.4, 0.85, 0.3 }, color = "#fff4e0", ambient = "#3c4660" }
    local fog = { color = FOG_COLOR, near = 7, far = 19 }
    local terrain_opts = { viewProjection = view_proj, depth = depth, light = light, fog = fog }
    local cube_opts = { model = cube_model, viewProjection = view_proj, depth = depth, texture = crate,
                        light = light, fog = fog }
    local torus_opts = { model = torus_model, viewProjection = view_proj, depth = depth, light = light, fog = fog }
    local crystal_opts = { model = crystal_model, viewProjection = view_proj, depth = depth, light = light,
                           fog = fog, color = "#7cf0ff" }
    local crystal_colors = { "#7cf0ff", "#ff7ce5", "#ffe27c", "#9dff7c", "#c49bff" }
    local panel <close>, panel_pad = bake_panel(132 * hs, 40 * hs, 10 * hs)
    local hud = string.format("%dpx %s", math.max(1, math.floor(13 * hs + 0.5)), family)
    local hud_small = string.format("%dpx %s", math.max(1, math.floor(10 * hs + 0.5)), family)
    local frame_options = { discard = true }
    ctx.textAlign = "left"
    ctx.textBaseline = "top"

    local function render_world(t)
        local angle = t * 0.35
        view:lookAt(9 * math.cos(angle), 4.2 + math.sin(t * 0.5) * 0.8, 9 * math.sin(angle), 0, 0.3, 0, 0, 1, 0)
        view_proj:multiply(projection, view)
        cube_model:identity():translate(-2.2, 1.3 + math.sin(t * 2) * 0.25, 0.6):rotate(t * cube_spin, 0.3, 1, 0.2):scale(1.3, 1.3, 1.3)
        torus_model:identity():translate(2.0, 1.4, -0.8):rotate(t * torus_tilt, 1, 0, 0.3):rotate(t * torus_spin, 0, 1, 0)
        frame_ctx:drawImage(sky, 0, 0)
        depth:clear()
        local triangles = frame_ctx:drawMesh(terrain, terrain_opts)
        triangles = triangles + frame_ctx:drawMesh(cube, cube_opts)
        triangles = triangles + frame_ctx:drawMesh(torus, torus_opts)
        for i = 1, CRYSTALS do
            local a = t * 0.8 + i / CRYSTALS * 2 * math.pi
            crystal_model:identity():translate(math.cos(a) * 4.5, 2.2 + math.sin(t * 2 + i) * 0.4, math.sin(a) * 4.5)
                :rotate(t * crystal_spin + i * crystal_phase, 0, 1, 0):scale(0.35, 0.6, 0.35)
            crystal_opts.color = crystal_colors[i]
            triangles = triangles + frame_ctx:drawMesh(crystal, crystal_opts)
        end
        return triangles
    end

    local frames, present_total, fps, triangles = 0, 0, 0, 0
    local started = time.millis()
    while true do
        screen:beginFrame(frame_options)
        triangles = render_world((time.millis() - started) / 1000)
        if frame then ctx:drawImage(frame, 0, 0, output_w, output_h) end
        ctx:drawImage(panel, 8 * hs - panel_pad, 8 * hs - panel_pad)
        ctx.font = hud
        ctx.fillStyle = 0xFFF5F7FB
        ctx:fillText(string.format("%.1f FPS", fps), 16 * hs, 11 * hs)
        ctx.font = hud_small
        ctx.fillStyle = 0xFFB8C2E0
        ctx:fillText(string.format("%d triangles", triangles), 16 * hs, 30 * hs)
        screen:endFrame()
        frames, present_total = frames + 1, present_total + screen:stats().presentUs
        fps = frames * 1000 / math.max(1, time.millis() - started)
        if time.millis() - started >= duration_ms then break end
    end
    local shot_path = "none"
    if shot then
        local path = storage.join_path(storage.get_root_dir(), string.format("game_3d_%dx%d.jpg", info.width, info.height))
        local frame <close>, shot_err = screen:screenshot()
        local saved
        if frame then saved, shot_err = image.save_file(path, frame) end
        shot_path = saved and path or "error:" .. tostring(shot_err and shot_err.code)
    end
    assert(frames > 0 and triangles > 0, "3D loop produced no frames or no triangles")
    print(string.format("GAME|3d|w=%d|h=%d|render_scale=%d|frames=%d|fps=%.1f|present_us=%d|triangles=%d|font=%s|shot=%s|status=PASS",
        info.width, info.height, render_scale, frames, fps, present_total // frames, triangles, font and "ttf" or "builtin", shot_path))
end, debug.traceback)

screen:close()
if font then font:close() end
if not ok then
    print("GAME|3d|error|" .. tostring(err):gsub("[\r\n]+", " "))
    error(err, 0)
end
