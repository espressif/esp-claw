---
{
  "name": "light_switch",
  "description": "Turn a board light on or off, set LED strip color or brightness, and control GPIO lights. Requires board_hardware_info skill."
}
---

# Light Switch

Read `board_hardware_info` first and take pins only from it; never rely on a script's default `io` (38). Then run exactly one script with `lua_exec`. Report its result or error directly and do not retry with changed arguments unless the user asks.

## LED Strip

Prefer an `led_strip` device. Use its occupied RMT TX `gpio` as `io` and its `max_leds` as `led_count` (default 1).

Args: `io`, `led_count`, `enabled` (default true), `brightness` 0–255 (default 255), `color` `{r,g,b}` 0–255 each (default white).

```json
{"path":"{CUR_SKILL_DIR}/scripts/led_strip_switch.lua","args":{"io":46,"led_count":3,"enabled":true,"brightness":128,"color":{"r":255,"g":0,"b":0}}}
```

## GPIO Light

Without an LED strip, look for a light-like device name (`flashlight`, `led_*`, `*_led`, or containing `light`), especially with `chip: gpio_led` or `type: gpio_ctrl`. Use its `gpio` or `pin` as `io`.

Args: `io`, `enabled` (default true), `active_level` 0 or 1 (default 1), `brightness`. Lights are binary: color is ignored and `brightness: 0` means off. Take `active_level` from hardware info; if it is not stated, keep 1 and do not claim active-low behavior.

```json
{"path":"{CUR_SKILL_DIR}/scripts/gpio_light_switch.lua","args":{"io":43,"enabled":true,"active_level":0}}
```

If the board declares neither, tell the user it has no controllable light and stop.
