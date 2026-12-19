-- SSD1306 OLED demo over I2C.
-- Args (optional): port=0, sda=14, scl=13, freq_hz=400000, addr=0x3C.
local i2c = require("i2c")
local time = require("time")

local a = type(args) == "table" and args or {}
local function int_arg(k, default)
    return type(a[k]) == "number" and math.floor(a[k]) or default
end

local I2C_PORT = int_arg("port", 0)
local SDA_GPIO = int_arg("sda", 14)
local SCL_GPIO = int_arg("scl", 13)
local FREQ_HZ = int_arg("freq_hz", 400000)
local OLED_ADDR = int_arg("addr", 0x3C)

local function load_ssd1306_driver()
    local candidates = {
        "ssd1306",
    }

    local errors = {}
    for _, name in ipairs(candidates) do
        local ok, mod = pcall(require, name)
        if ok then
            return mod, name
        end
        errors[#errors + 1] = string.format("%s => %s", name, tostring(mod))
    end

    error("[ssd1306_demo] failed to load SSD1306 driver: " .. table.concat(errors, " | "))
end

local function has_addr(addrs, target)
    for _, addr in ipairs(addrs) do
        if addr == target then
            return true
        end
    end
    return false
end

local function draw_border(display)
    display:fill_rect(0, 0, display.width, 1, true)
    display:fill_rect(0, display.height - 1, display.width, 1, true)
    display:fill_rect(0, 0, 1, display.height, true)
    display:fill_rect(display.width - 1, 0, 1, display.height, true)
end

local function draw_checker(display, x, y, w, h, cell)
    for yy = 0, h - 1 do
        for xx = 0, w - 1 do
            local block = (math.floor(xx / cell) + math.floor(yy / cell)) % 2 == 0
            display:pixel(x + xx, y + yy, block)
        end
    end
end

local bus = nil
local dev = nil
local display = nil

local function cleanup()
    if display then
        pcall(function() display:close() end)
        display = nil
    end
    if dev then
        pcall(function() dev:close() end)
        dev = nil
    end
    if bus then
        pcall(function() bus:close() end)
        bus = nil
    end
end

local ok, err = pcall(function()
    print(string.format(
        "[ssd1306_demo] open I2C port=%d sda=%d scl=%d freq=%d addr=0x%02X",
        I2C_PORT,
        SDA_GPIO,
        SCL_GPIO,
        FREQ_HZ,
        OLED_ADDR
    ))

    bus = i2c.new(I2C_PORT, SDA_GPIO, SCL_GPIO, FREQ_HZ)
    local addrs = bus:scan()
    if #addrs == 0 then
        error("[ssd1306_demo] no I2C device found")
    end
    if not has_addr(addrs, OLED_ADDR) then
        error(string.format("[ssd1306_demo] SSD1306 not found at 0x%02X", OLED_ADDR))
    end

    dev = bus:device(OLED_ADDR)
    print("[ssd1306_demo] i2c device opened")
    local ssd1306, driver_name = load_ssd1306_driver()
    print("[ssd1306_demo] driver loaded from " .. driver_name)
    display = ssd1306.new(dev, {
        width = 128,
        height = 64,
        addr = OLED_ADDR,
    })

    display:init()
    print("[ssd1306_demo] panel initialized")

    display:clear(false)
    display:show()
    print("[ssd1306_demo] clear black")
    time.sleep_ms(700)

    display:clear(true)
    display:show()
    print("[ssd1306_demo] full white")
    time.sleep_ms(700)

    display:invert(true)
    print("[ssd1306_demo] invert on")
    time.sleep_ms(500)
    display:invert(false)
    print("[ssd1306_demo] invert off")

    display:clear(false)
    draw_border(display)
    display:show()
    print("[ssd1306_demo] border")
    time.sleep_ms(900)

    display:clear(false)
    draw_checker(display, 16, 8, 96, 32, 4)
    draw_border(display)
    display:show()
    print("[ssd1306_demo] checkerboard")
    time.sleep_ms(1000)

    display:clear(false)
    draw_border(display)
    display:draw_text(10, 10, "SSD1306 OK", true)
    display:draw_text(10, 26, "128X64 0X3C", true)
    display:draw_text(10, 42, "I2C TEST", true)
    display:show()
    print("[ssd1306_demo] text frame")
    time.sleep_ms(3000)

    print("[ssd1306_demo] done")
end)

cleanup()
if not ok then
    print("[ssd1306_demo] ERROR: " .. tostring(err))
    error(err)
end
