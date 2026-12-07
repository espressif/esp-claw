-- 2D game scene: cached parallax surfaces, a pixel-art tile atlas, rotating and scaling alpha sprites,
-- particles, baked soft shadows and a vector-font HUD. Large screens render the world at a reduced internal
-- resolution (render_scale) and upscale it; the HUD stays sharp. Prints one GAME|2d line ending in status=PASS.
local display = require("display")
local image = require("image")
local storage = require("storage")
local time = require("time")

local options = type(args) == "table" and args or {}
local duration_ms = math.tointeger(options.duration_ms or 6000) or 6000
local font_path = options.font or "/system/fonts/NotoSansSC-Regular-sub.ttf"
local shot = options.shot ~= false
local ASTEROIDS, MAX_PARTICLES, MAX_BULLETS, FIRE_INTERVAL = 6, 160, 24, 0.18
local LARGE_SCREEN_PIXELS = 400000
local FONT_FAMILY = "game-2d"

-- xorshift32 masked to 32 bits, so it also works on firmware built with 32-bit Lua integers.
local seed = 20260
local function rand()
    seed = (seed ~ (seed << 13)) & 0xFFFFFFFF
    seed = seed ~ (seed >> 17)
    seed = (seed ~ (seed << 5)) & 0xFFFFFFFF
    return (seed & 0x7FFFFFFF) / 2147483648
end

local screen = assert(display.open())
local info = screen:info()
local render_scale = math.tointeger(options.render_scale) or (info.width * info.height > LARGE_SCREEN_PIXELS and 2 or 1)
local w, h = info.width // render_scale, info.height // render_scale
local s, hs = h / 240, info.height / 240
local font = display.loadFont(FONT_FAMILY, font_path)
local family = font and FONT_FAMILY or "sans-serif"
local tile_scale = math.max(2, math.floor(2 * s))
local tile = 16 * tile_scale
local ground_y = h - tile

-- Horizontally periodic ridge so parallax layers tile seamlessly.
local function ridge(ctx, lw, lh, base, waves)
    local points, n = { 0, lh }, 64
    for i = 0, n do
        local x, y = i / n, base
        for _, wave in ipairs(waves) do y = y - wave[2] * math.sin(2 * math.pi * wave[1] * x + wave[3]) end
        points[#points + 1], points[#points + 2] = x * lw, y
    end
    points[#points + 1], points[#points + 2] = lw, lh
    ctx:fillPolygon(points)
end

local function build_sky()
    local sky = display.OffscreenCanvas(w, h, { format = info.format })
    local ctx = sky:getContext("2d")
    local dusk = ctx:createLinearGradient(0, 0, 0, h)
    dusk:addColorStop(0, "#0b1030")
    dusk:addColorStop(0.5, "#3b2a6b")
    dusk:addColorStop(1, "#f08a5d")
    ctx.fillStyle = dusk
    ctx:fillRect(0, 0, w, h)
    local sx, sy, sr = w * 0.72, h * 0.55, h * 0.2
    local glow = ctx:createRadialGradient(sx, sy, 0, sx, sy, sr * 1.8)
    glow:addColorStop(0, "#ffb36b90")
    glow:addColorStop(1, "#ffb36b00")
    ctx.fillStyle = glow
    ctx:fillCircle(sx, sy, sr * 1.8)
    local sun = ctx:createLinearGradient(0, sy - sr, 0, sy + sr)
    sun:addColorStop(0, "#fff1a8")
    sun:addColorStop(1, "#ff7a59")
    ctx.fillStyle = sun
    ctx:fillCircle(sx, sy, sr)
    for i = 1, 70 do
        local x, y, r = rand() * w, rand() * h * 0.45, (0.4 + rand() * 0.8) * s
        ctx.fillStyle = (math.floor(70 + rand() * 170) << 24) | 0xFFFFFF
        ctx:fillCircle(x, y, r)
    end
    return sky
end

local function build_layer(lh, waves, top, bottom, trees)
    local layer = display.OffscreenCanvas(w, lh)
    local ctx = layer:getContext("2d")
    local gradient = ctx:createLinearGradient(0, 0, 0, lh)
    gradient:addColorStop(0, top)
    gradient:addColorStop(1, bottom)
    ctx.fillStyle = gradient
    ridge(ctx, w, lh, lh * 0.55, waves)
    ctx.fillStyle = "#0a1a2a"
    for i = 1, trees do
        local x, size = rand() * w, (5 + rand() * 6) * s
        local y = lh * (0.55 + rand() * 0.25)
        ctx:fillTriangle(x, y - size * 2.2, x - size * 0.7, y, x + size * 0.7, y)
        ctx:fillRect(x - size * 0.12, y, size * 0.24, size * 0.4)
    end
    return layer
end

local function build_atlas()
    local atlas = display.OffscreenCanvas(64, 16)
    local ctx = atlas:getContext("2d")
    ctx.fillStyle = "#7a4a2a"
    ctx:fillRect(0, 0, 16, 16)
    ctx.fillStyle = "#43c463"
    ctx:fillRect(0, 0, 16, 5)
    ctx.fillStyle = "#2a8f45"
    ctx:fillRect(0, 5, 16, 1)
    ctx.fillStyle = "#5c3820"
    for i = 0, 3 do ctx:fillRect(i * 4 + 1, 8 + (i % 2) * 3, 2, 2) end
    ctx.fillStyle = "#b5523b"
    ctx:fillRect(16, 0, 16, 16)
    ctx.fillStyle = "#6e2c20"
    for row = 0, 3 do
        local offset = (row % 2) * 4
        ctx:fillRect(16, row * 4 + 3, 16, 1)
        ctx:fillRect(16 + offset + 3, row * 4, 1, 3)
        ctx:fillRect(16 + offset + 11, row * 4, 1, 3)
    end
    ctx.fillStyle = "#ffd34d"
    ctx:fillCircle(56, 8, 7)
    ctx.fillStyle = "#f2a900"
    ctx:fillCircle(56, 8, 5)
    ctx.fillStyle = "#fff2a8"
    ctx:fillRect(55, 4, 2, 8)
    return atlas
end

local function build_ship()
    local ship = display.OffscreenCanvas(64, 40)
    local ctx = ship:getContext("2d")
    local body = ctx:createLinearGradient(0, 4, 0, 36)
    body:addColorStop(0, "#e8f1ff")
    body:addColorStop(0.5, "#7da7ff")
    body:addColorStop(1, "#3550b0")
    ctx.fillStyle = body
    ctx:fillPolygon({ 4, 12, 40, 6, 62, 20, 40, 34, 4, 28 })
    ctx.fillStyle = "#ff5d8f"
    ctx:fillPolygon({ 10, 4, 28, 10, 14, 14 })
    ctx:fillPolygon({ 10, 36, 28, 30, 14, 26 })
    local cockpit = ctx:createLinearGradient(32, 14, 48, 24)
    cockpit:addColorStop(0, "#a8fff4")
    cockpit:addColorStop(1, "#2bb7c9")
    ctx.fillStyle = cockpit
    ctx:fillRoundRect(32, 14, 16, 10, 5)
    return ship
end

local function build_rock()
    local rock, points = display.OffscreenCanvas(48, 48), {}
    local ctx = rock:getContext("2d")
    for i = 0, 11 do
        local a, r = i / 12 * 2 * math.pi, 18 + rand() * 5
        points[#points + 1], points[#points + 2] = 24 + r * math.cos(a), 24 + r * math.sin(a)
    end
    local gradient = ctx:createRadialGradient(18, 16, 0, 18, 16, 30)
    gradient:addColorStop(0, "#c9b59a")
    gradient:addColorStop(1, "#5a4636")
    ctx.fillStyle = gradient
    ctx:fillPolygon(points)
    ctx.fillStyle = "#00000040"
    ctx:fillCircle(30, 28, 5)
    ctx:fillCircle(17, 30, 3)
    ctx.fillStyle = "#00000030"
    ctx:fillCircle(22, 15, 4)
    return rock
end

-- Blurred shadows are smooth and static, so they are rendered once and composited every frame.
local function bake_shadow(sw, sh, radius, blur, color)
    local pad = math.ceil(blur * 1.5) + 1
    local surface = display.OffscreenCanvas(math.ceil(sw) + pad * 2, math.ceil(sh) + pad * 2)
    local ctx = surface:getContext("2d")
    ctx.fillStyle = color
    ctx:fillShadow(pad, pad, sw, sh, radius, blur)
    return surface, pad + sw / 2, pad + sh / 2
end

local function bake_panel(pw, ph, radius)
    local pad = math.ceil(12 * hs * 1.5) + 1
    local surface = display.OffscreenCanvas(math.ceil(pw) + pad * 2, math.ceil(ph) + pad * 2)
    local ctx = surface:getContext("2d")
    ctx.fillStyle = "#00000080"
    ctx:fillShadow(pad, pad + 2 * hs, pw, ph, radius, 12 * hs)
    ctx.fillStyle = 0xBE101428
    ctx:fillRoundRect(pad, pad, pw, ph, radius)
    return surface, pad
end

local ok, err = xpcall(function()
    local ctx = screen:getContext("2d")
    local frame <close> = render_scale > 1 and display.OffscreenCanvas(w, h, { format = info.format }) or nil
    local frame_ctx = frame and frame:getContext("2d") or ctx
    local output_w, output_h = w * render_scale, h * render_scale
    local sky <close> = build_sky()
    local far <close> = build_layer(math.floor(h * 0.3), { { 2, h * 0.06, 0.3 }, { 5, h * 0.025, 1.1 } }, "#4a3d86", "#251d4d", 0)
    local near_y = math.floor(h * 0.6)
    local near <close> = build_layer(ground_y - near_y + 2, { { 3, h * 0.04, 2.0 }, { 7, h * 0.015, 0.4 } }, "#2a3d6e", "#0c1328", 24)
    local atlas <close> = build_atlas()
    local ship_image <close> = build_ship()
    local rock_image <close> = build_rock()
    local far_y = math.floor(h * 0.42)

    local glow_width, core_width = 6 * s, 2 * s
    local rock_spin, ship_tilt = math.rad(240), math.rad(12)
    local shadow_y = ground_y - s
    local rock_shadow <close>, rock_ox, rock_oy = bake_shadow(40 * s, 6 * s, 3 * s, 6 * s, "#00000050")
    local ship_shadow <close>, ship_ox, ship_oy = bake_shadow(44 * s, 8 * s, 4 * s, 8 * s, "#00000060")
    local pw, ph = 150 * hs, 46 * hs
    local panel <close>, panel_pad = bake_panel(pw, ph, 10 * hs)
    local hp_gradient = ctx:createLinearGradient(0, 0, 120 * hs, 0)
    hp_gradient:addColorStop(0, "#43e97b")
    hp_gradient:addColorStop(1, "#38f9d7")
    local hud = string.format("%dpx %s", math.max(1, math.floor(14 * hs + 0.5)), family)
    local hud_small = string.format("%dpx %s", math.max(1, math.floor(10 * hs + 0.5)), family)
    local frame_options = { discard = true }
    ctx.textBaseline = "top"
    frame_ctx.lineCap = "round"

    local ship = { x = w * 0.22, y = h * 0.45, fire = 0 }
    local rocks, bullets, particles = {}, {}, {}
    local bullet_count, particle_count = 0, 0
    for i = 1, MAX_BULLETS do bullets[i] = { x = 0, y = 0 } end
    for i = 1, MAX_PARTICLES do particles[i] = { x = 0, y = 0, vx = 0, vy = 0, life = 0 } end
    local function recycle(pool, index, count)
        local item = pool[index]
        if index < count then table.move(pool, index + 1, count, index) end
        pool[count] = item
        return count - 1
    end
    local function spawn_rock(rock, initial)
        rock.x = initial and w * (0.5 + rand() * 0.6) or w + 40 * s
        rock.y = h * (0.12 + rand() * 0.55)
        rock.vx = -(40 + rand() * 70) * s
        rock.spin = (rand() - 0.5) * rock_spin
        rock.angle = rand() * 2 * math.pi
        rock.size = 0.7 + rand() * 0.8
    end
    for i = 1, ASTEROIDS do rocks[i] = {}; spawn_rock(rocks[i], true) end
    local function burst(x, y, count)
        for _ = 1, count do
            if particle_count >= MAX_PARTICLES then return end
            local a, v = rand() * 2 * math.pi, (30 + rand() * 120) * s
            particle_count = particle_count + 1
            local p = particles[particle_count]
            p.x, p.y, p.vx, p.vy, p.life = x, y, math.cos(a) * v, math.sin(a) * v, 0.5 + rand() * 0.6
        end
    end

    local score, kills, hp = 0, 0, 1
    local function update(dt, t)
        ship.y = h * 0.42 + math.sin(t * 1.7) * h * 0.2
        ship.fire = ship.fire - dt
        if ship.fire <= 0 and bullet_count < MAX_BULLETS then
            ship.fire = FIRE_INTERVAL
            bullet_count = bullet_count + 1
            local b = bullets[bullet_count]
            b.x, b.y = ship.x + 28 * s, ship.y
        end
        for i = bullet_count, 1, -1 do
            local b = bullets[i]
            b.x = b.x + 420 * s * dt
            if b.x > w + 20 then bullet_count = recycle(bullets, i, bullet_count) end
        end
        for _, rock in ipairs(rocks) do
            rock.x, rock.angle = rock.x + rock.vx * dt, rock.angle + rock.spin * dt
            local radius = 20 * s * rock.size
            for i = bullet_count, 1, -1 do
                local b = bullets[i]
                if (b.x - rock.x) ^ 2 + (b.y - rock.y) ^ 2 < radius * radius then
                    bullet_count = recycle(bullets, i, bullet_count)
                    burst(rock.x, rock.y, 24)
                    score, kills = score + 10, kills + 1
                    spawn_rock(rock, false)
                    break
                end
            end
            if (ship.x - rock.x) ^ 2 + (ship.y - rock.y) ^ 2 < (radius + 14 * s) ^ 2 then
                burst(ship.x, ship.y, 12)
                hp = math.max(0.1, hp - 0.15)
                spawn_rock(rock, false)
            end
            if rock.x < -60 * s then spawn_rock(rock, false) end
        end
        for i = particle_count, 1, -1 do
            local p = particles[i]
            p.x, p.y, p.vy, p.life = p.x + p.vx * dt, p.y + p.vy * dt, p.vy + 60 * s * dt, p.life - dt
            if p.life <= 0 then particle_count = recycle(particles, i, particle_count) end
        end
        burst(ship.x - 30 * s, ship.y + (rand() - 0.5) * 6 * s, 1)
    end

    local function draw_rotated(source, x, y, angle, scale, ox, oy)
        frame_ctx:save()
        frame_ctx:translate(x, y)
        frame_ctx:rotate(angle)
        frame_ctx:scale(scale, scale)
        frame_ctx:drawImage(source, -ox, -oy)
        frame_ctx:restore()
    end

    local function render_world(t)
        frame_ctx:drawImage(sky, 0, 0)
        local scroll_far, scroll_near, scroll_ground = (t * 12 * s) % w, (t * 30 * s) % w, (t * 70 * s) % tile
        frame_ctx:drawImage(far, -scroll_far, far_y)
        frame_ctx:drawImage(far, w - scroll_far, far_y)
        frame_ctx:drawImage(near, -scroll_near, near_y)
        frame_ctx:drawImage(near, w - scroll_near, near_y)
        -- Floating brick platform with spinning coins, scrolling with the ground. Pixel-art tiles
        -- stay crisp; the squashed coins are smoothed.
        local platform_x = w - ((t * 70 * s) % (w + tile * 6))
        frame_ctx.imageSmoothingEnabled = false
        for i = 0, 3 do
            frame_ctx:drawImage(atlas, 16, 0, 16, 16, platform_x + i * tile, ground_y - tile * 3, tile, tile)
        end
        for x = -scroll_ground, w, tile do
            frame_ctx:drawImage(atlas, 0, 0, 16, 16, x, ground_y, tile, tile)
        end
        frame_ctx.imageSmoothingEnabled = true
        for i = 0, 3 do
            local scale_x = tile_scale * math.max(0.08, math.abs(math.cos(t * 4 + i * 0.6)))
            frame_ctx:save()
            frame_ctx:translate(platform_x + i * tile + tile / 2, ground_y - tile * 4 + math.sin(t * 3 + i) * 4 * s)
            frame_ctx:scale(scale_x, tile_scale)
            frame_ctx:drawImage(atlas, 48, 0, 16, 16, -8, -8, 16, 16)
            frame_ctx:restore()
        end

        for _, rock in ipairs(rocks) do
            frame_ctx:save()
            frame_ctx:translate(rock.x, shadow_y)
            frame_ctx:scale(rock.size, 1)
            frame_ctx:drawImage(rock_shadow, -rock_ox, -rock_oy)
            frame_ctx:restore()
            draw_rotated(rock_image, rock.x, rock.y, rock.angle, s * rock.size, 24, 24)
        end
        for i = 1, bullet_count do
            local b = bullets[i]
            frame_ctx.strokeStyle = 0x50FF5D8F
            frame_ctx.lineWidth = glow_width
            frame_ctx:line(b.x - 14 * s, b.y, b.x, b.y)
            frame_ctx.strokeStyle = 0xFFFFF4FA
            frame_ctx.lineWidth = core_width
            frame_ctx:line(b.x - 12 * s, b.y, b.x, b.y)
        end
        for i = 1, particle_count do
            local p = particles[i]
            local a = math.floor(math.min(1, p.life) * 230)
            frame_ctx.fillStyle = (a << 24) | 0x00FF003C | (math.floor(120 + p.life * 100) << 8)
            frame_ctx:fillCircle(p.x, p.y, (1 + p.life * 2.5) * s)
        end
        frame_ctx:drawImage(ship_shadow, ship.x - ship_ox, shadow_y - ship_oy)
        draw_rotated(ship_image, ship.x, ship.y, math.cos(t * 1.7) * ship_tilt, s, 32, 20)
    end

    local function render_hud(fps)
        ctx:drawImage(panel, 8 * hs - panel_pad, 8 * hs - panel_pad)
        ctx.textAlign = "left"
        ctx.font = hud
        ctx.fillStyle = 0xFFF5F7FB
        ctx:fillText(string.format("SCORE %05d", score), 16 * hs, 12 * hs)
        ctx.fillStyle = 0x20FFFFFF
        ctx:fillRoundRect(16 * hs, 36 * hs, 120 * hs, 8 * hs, 4 * hs)
        ctx.fillStyle = hp_gradient
        ctx:fillRoundRect(16 * hs, 36 * hs, 120 * hs * hp, 8 * hs, 4 * hs)
        ctx.textAlign = "right"
        ctx.font = hud_small
        ctx.fillStyle = 0xFFB8C2E0
        ctx:fillText(string.format("%.1f FPS", fps), info.width - 16 * hs, 10 * hs)
    end

    local frames, present_total, fps, t = 0, 0, 0, 0
    local started = time.millis()
    while true do
        local dt_ms = screen:beginFrame(frame_options)
        local dt = math.min(0.05, dt_ms / 1000)
        t = t + dt
        update(dt, t)
        render_world(t)
        if frame then ctx:drawImage(frame, 0, 0, output_w, output_h) end
        render_hud(fps)
        screen:endFrame()
        frames, present_total = frames + 1, present_total + screen:stats().presentUs
        fps = frames * 1000 / math.max(1, time.millis() - started)
        if time.millis() - started >= duration_ms then break end
    end
    local shot_path = "none"
    if shot then
        local path = storage.join_path(storage.get_root_dir(), string.format("game_2d_%dx%d.jpg", info.width, info.height))
        local frame <close>, shot_err = screen:screenshot()
        local saved
        if frame then saved, shot_err = image.save_file(path, frame) end
        shot_path = saved and path or "error:" .. tostring(shot_err and shot_err.code)
    end
    assert(frames > 0 and kills > 0, "game loop produced no frames or no hits")
    print(string.format("GAME|2d|w=%d|h=%d|render_scale=%d|frames=%d|fps=%.1f|present_us=%d|kills=%d|particles=%d|font=%s|shot=%s|status=PASS",
        info.width, info.height, render_scale, frames, fps, present_total // frames, kills, particle_count, font and "ttf" or "builtin", shot_path))
end, debug.traceback)

screen:close()
if font then font:close() end
if not ok then
    print("GAME|2d|error|" .. tostring(err):gsub("[\r\n]+", " "))
    error(err, 0)
end
