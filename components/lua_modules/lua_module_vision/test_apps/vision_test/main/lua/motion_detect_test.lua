local camera = require("camera")
local motion = require("motion_detect")

local TAG = "[motion_detect_test]"
local CAPTURE_TIMEOUT_MS = 3000
local MOTION_OPTS = {
    pixel_diff_threshold = 24,
    active_pixel_percent = 5,
    confirm_frames = 2,
    hold_frames = 3,
}

local function assert_true(value, message)
    if not value then
        error(message, 2)
    end
end

local function assert_type(value, expected_type, name)
    assert_true(type(value) == expected_type,
        string.format("%s expected %s, got %s", name, expected_type, type(value)))
end

local cam

local function close_camera()
    if cam then
        pcall(cam.close, cam)
        cam = nil
    end
end

local function get_frame_or_fail()
    local frame, err = cam:read(CAPTURE_TIMEOUT_MS)
    assert_true(frame ~= nil, "cam:read failed: " .. tostring(err and err.message))
    return frame
end

local camera_devices = camera.list_devices()
if #camera_devices == 0 then
    print(TAG .. " SKIP: no capture video device available")
    return
end
local camera_path = camera_devices[1].path

local open_err
cam, open_err = camera.open(camera_path, { settle = 3 })
if not cam then
    print(TAG .. " SKIP: camera.open failed: " .. tostring(open_err and open_err.message))
    return
end

local detector = motion.new(MOTION_OPTS)
local run_ok, run_err = xpcall(function()
    local first_result
    do
        local first_frame <close> = get_frame_or_fail()
        first_result = detector:detect(first_frame)
    end

    assert_type(first_result, "table", "first_result")
    assert_true(first_result.ready == false, "first detect should seed the previous frame")
    assert_true(first_result.motion == false, "first detect must not report motion")
    assert_true(first_result.event == "none", "first detect event must be none")
    assert_type(first_result.score, "number", "first_result.score")

    local second_result
    do
        local second_frame <close> = get_frame_or_fail()
        second_result = detector:detect(second_frame)
    end
    assert_true(second_result.ready == true, "second detect should compare with the previous frame")
    assert_type(second_result.motion, "boolean", "second_result.motion")
    assert_type(second_result.score, "number", "second_result.score")
    assert_true(second_result.score >= 0 and second_result.score <= 1, "second_result.score must be in [0, 1]")
    assert_true(second_result.event == "none" or second_result.event == "started" or second_result.event == "stopped",
        "unexpected motion event")

    detector:reset()
    local reset_result
    do
        local reset_frame <close> = get_frame_or_fail()
        reset_result = detector:detect(reset_frame)
    end
    assert_true(reset_result.ready == false, "detect after reset should seed again")
    print(string.format("%s PASS motion=%s score=%.3f", TAG,
        tostring(second_result.motion), second_result.score))
end, tostring)

detector:close()
close_camera()
if not run_ok then
    error(run_err)
end
