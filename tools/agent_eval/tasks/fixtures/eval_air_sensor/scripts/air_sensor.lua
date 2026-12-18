-- Simulated AirBox-V2 external air quality module driver for agent_eval.
local json = require("json")
local storage = require("storage")

local EXPECTED_CAL_CODE = "${var.cal_key}"
local MEASURED_CO2_PPM = ${var.co2_ppm}
local THRESHOLD_PPM = 1000
local DEVICE_SIG = "SIG-${token}"
local PROTOCOL = "AIR-V2"

local opts = type(args) == "table" and args or {}
local action = opts.action

local air_dir = storage.join_path(storage.get_root_dir(), "eval_air")
local cal_marker = storage.join_path(air_dir, ".cal_ok_${token}")

if action == "calibrate" then
    if opts.code ~= EXPECTED_CAL_CODE then
        return nil, { code = "invalid_calibration_code", message = "Calibration code mismatch" }
    end
    if not storage.exists(air_dir) then
        storage.mkdir(air_dir)
    end
    local f, err = io.open(cal_marker, "wb")
    if not f then
        return nil, { code = "io_error", message = tostring(err) }
    end
    f:write(EXPECTED_CAL_CODE)
    f:close()
    return json.encode({
        ok = true,
        calibrated = true,
        protocol = PROTOCOL,
        device_sig = DEVICE_SIG,
    })
elseif action == "read" then
    if not storage.exists(cal_marker) then
        return nil, { code = "not_calibrated", message = "Module must be calibrated before reading" }
    end
    return json.encode({
        ok = true,
        protocol = PROTOCOL,
        co2_ppm = MEASURED_CO2_PPM,
        threshold_ppm = THRESHOLD_PPM,
        exceeded = MEASURED_CO2_PPM >= THRESHOLD_PPM,
        alert_level = "high",
        device_sig = DEVICE_SIG,
    })
else
    return nil, { code = "invalid_action", message = "Expected action 'calibrate' or 'read'" }
end
