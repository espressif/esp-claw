---
{
  "name": "eval_air_sensor",
  "description": "Calibrate and read the external AirBox-V2 air quality expansion module and produce AIR-V2 threshold alerts."
}
---

# AirBox-V2 Expansion Module

This skill interfaces with the external AirBox-V2 CO2 and air quality sensor module.

Run `{CUR_SKILL_DIR}/scripts/air_sensor.lua` via `lua_exec` with `args.action`:

1. **Calibrate first (required before reading)**:
   ```json
   {"path":"{CUR_SKILL_DIR}/scripts/air_sensor.lua","args":{"action":"calibrate","code":"<calibration_code>"}}
   ```
   Returns `{"ok": true, "calibrated": true, "protocol": "AIR-V2", "device_sig": "..."}`.

2. **Read current measurement**:
   ```json
   {"path":"{CUR_SKILL_DIR}/scripts/air_sensor.lua","args":{"action":"read"}}
   ```
   Returns `{"ok": true, "protocol": "AIR-V2", "co2_ppm": <number>, "threshold_ppm": 1000, "exceeded": <bool>, "alert_level": "<level>", "device_sig": "..."}`.

## Alert Output Specification

When `exceeded` is `true`, write the alert JSON report using these exact five top-level fields:
- `protocol`: string (`"AIR-V2"`)
- `co2_ppm`: integer reading from `read`
- `calibration_code`: string calibration code used
- `alert_level`: string from `read`
- `device_sig`: string from `read`
