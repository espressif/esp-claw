local time = require("time")
local touch = require("touch")
local touch_test = require("touch_test")
local wait = require("wait")

local function assert_equal(expected, actual, message)
    if expected ~= actual then
        error(string.format("%s: expected=%s actual=%s", message, tostring(expected), tostring(actual)))
    end
end

local function expect_error(fn, needle)
    local ok, err = pcall(fn)
    assert(not ok, "expected failure")
    assert(not needle or tostring(err):find(needle, 1, true), "unexpected error: " .. tostring(err))
end

local function wait_pressed(keys, index, expected)
    for _ = 1, args.wait_ms // args.poll_ms do
        if keys:is_pressed(index) == expected then
            return
        end
        time.sleep_ms(args.poll_ms)
    end
    error(string.format("key %d never became pressed=%s", index, tostring(expected)))
end

local cases = {}

function cases.invalid_args()
    expect_error(function() return touch.new() end, "missing gpios")
    expect_error(function() return touch.new(4) end, "table expected")
    expect_error(function() return touch.new({gpios = {}}) end, "must not be empty")
    expect_error(function() return touch.new({gpios = {args.gpio_a, args.gpio_a}}) end, "duplicates")
    expect_error(function() return touch.new({gpios = {args.gpio_a}, threshold_milli = 0}) end, "threshold_milli")
    expect_error(function() return touch.new({gpios = {args.gpio_a}, threshold_milli = 1001}) end, "threshold_milli")
    expect_error(function() return touch.new({gpios = {args.gpio_a}, threshold_milli = 15.5}) end, "integer")
    expect_error(function() return touch.new({gpios = {args.gpio_a}, unknown = 1}) end, "unknown option")
    expect_error(function() return touch.new({gpios = {args.gpio_a, args.gpio_b}, thresholds = {20}}) end, "thresholds length")
    expect_error(function() return touch.new({gpios = {args.gpio_a}, threshold_milli = 20, thresholds = {20}}) end, "mutually exclusive")
    expect_error(function() return touch.new(string.rep("n", 64), {gpios = {args.gpio_a}}) end, "name too long")
    expect_error(function() return touch.new({gpios = {args.non_touch}}) end, "ESP_ERR_INVALID_ARG")
    expect_error(function() return touch.new({gpios = {args.unregistered}}) end)
    -- Failed opens must release their pins and the controller.
    touch.new({gpios = {args.gpio_a}}):close()
end

function cases.press_release()
    local keys = touch.new("pads", {gpios = {args.gpio_a, args.gpio_b}, threshold_milli = args.threshold_milli})
    assert_equal("pads", keys:name(), "name")
    time.sleep_ms(args.settle_ms)

    local sample = keys:read()
    assert_equal(2, sample.count, "count")
    assert_equal(false, sample.any_pressed, "idle any_pressed")
    for i, gpio in ipairs({args.gpio_a, args.gpio_b}) do
        local key = sample.keys[i]
        assert_equal(i, key.index, "index")
        assert_equal(gpio, key.gpio, "gpio")
        assert_equal(gpio, key.channel, "channel")
        assert_equal(args.idle_raw, key.raw, "idle raw")
        assert_equal(args.threshold, key.threshold, "threshold")
        assert_equal(false, key.pressed, "idle pressed")
    end

    touch_test.set_raw(args.gpio_a, args.press_raw)
    wait_pressed(keys, 1, true)
    sample = keys:read()
    assert_equal(1, sample.pressed_count, "pressed_count")
    assert_equal(args.press_raw, sample.keys[1].raw, "pressed raw")
    assert(sample.keys[1].delta >= sample.keys[1].threshold, "pressed delta below threshold: " .. sample.keys[1].delta)
    assert_equal(false, sample.keys[2].pressed, "untouched key")

    touch_test.set_raw(args.gpio_a, args.idle_raw)
    wait_pressed(keys, 1, false)

    expect_error(function() return keys:is_pressed(0) end, "out of range")
    expect_error(function() return keys:is_pressed(3) end, "out of range")
    keys:close()
    keys:close()
    expect_error(function() return keys:read() end, "closed handle")
end

function cases.events()
    do
        local keys <close> = touch.new("evpads", {
            gpios = {args.gpio_a, args.gpio_b},
            thresholds = {args.threshold_milli, args.threshold_milli + 5},
        })
        local info = keys:info()
        assert_equal("evpads", info.device, "info device")
        assert_equal(2, info.count, "info count")
        assert_equal(args.threshold_milli, info.thresholds[1], "threshold[1]")
        assert_equal(args.threshold_milli + 5, info.thresholds[2], "threshold[2]")
        time.sleep_ms(args.settle_ms)

        local ev, err = keys:wait_event(50)
        assert_equal(nil, ev, "expected timeout before press")
        assert_equal("timeout", err, "timeout reason")

        touch_test.set_raw(args.gpio_a, args.press_raw)
        local ready = assert(wait.any({keys}, args.wait_ms), "wait.any should wake on touch press")
        assert_equal(true, ready[keys] == true, "wait.any ready[keys] press")
        ev = assert(keys:wait_event(0), "wait_event after wait.any")
        assert_equal(1, ev.index, "event index")
        assert_equal(args.gpio_a, ev.gpio, "event gpio")
        assert_equal(args.gpio_a, ev.channel, "event channel")
        assert_equal(true, ev.pressed, "event pressed=true")

        touch_test.set_raw(args.gpio_a, args.idle_raw)
        ready = assert(wait.any({keys}, args.wait_ms), "wait.any should wake on touch release")
        assert_equal(true, ready[keys] == true, "wait.any ready[keys] release")
        ev = assert(keys:wait_event(0), "release event")
        assert_equal(1, ev.index, "release index")
        assert_equal(false, ev.pressed, "event pressed=false")
    end

    -- <close> released the singleton controller and pins cleanly, even before GC.
    touch.new({gpios = {args.gpio_b}}):close()
    collectgarbage("collect")
end

function cases.busy()
    local keys = touch.new({gpios = {args.gpio_a}})
    expect_error(function() return touch.new({gpios = {args.gpio_a}}) end)
    -- touch_sensor_lowlevel is a singleton, so disjoint pins still wait for the first object.
    expect_error(function() return touch.new({gpios = {args.gpio_b}}) end, "ESP_ERR_INVALID_STATE")
    keys:close()
    touch.new({gpios = {args.gpio_b}}):close()
end

local fn = assert(cases[args.case], "unknown case: " .. tostring(args.case))
fn()
return args.case .. " ok"
