# Lua Board Manager

`board_manager` provides board metadata and camera paths.

## API

- `board_manager.get_board_info()` returns `{ name, chip, version, description, manufacturer }`.
- `board_manager.get_camera_paths()` returns `{ dev_path, meta_path }`; `meta_path` may be absent.
- `board_manager.get_display_shape()` returns `{ shape, corner_radius }`. `shape` is `rect`, `rounded_rect` or `circle`; `corner_radius` is in pixels and is `0` unless `shape` is `rounded_rect`.
- `board_manager.get_orientation()` returns calibrated board orientation metadata relative to the upright display right-handed frame `display_rhs` (`+X` right, `+Y` up, `+Z` out of the screen toward the viewer). Returns `nil, err` (`ESP_ERR_NOT_SUPPORTED`) on boards without calibrated orientation metadata, or a table containing the configured sub-tables:
  - `imu`: `{ frame = "display_rhs", x, y, z }`, where `x`, `y`, and `z` are signed raw IMU axes (`"+x"`, `"-x"`, `"+y"`, `"-y"`, `"+z"`, `"-z"`) forming a right-handed basis aligned with display `+X/+Y/+Z`.
  - `camera`: `{ rotation, mirror_x, facing }`, where `rotation` (`0`, `90`, `180`, `270`) is the clockwise angle and `mirror_x` (boolean) is the post-rotation horizontal mirror needed to align raw camera frames with the upright display, and `facing` is `"back"`, `"front"`, or `"external"`.

All functions take no arguments. `get_board_info()`, `get_camera_paths()`, and `get_orientation()` return `nil, err` when the requested information is unavailable. Missing board metadata fields are returned as empty strings.

`get_display_shape()` always succeeds. Boards that declare no shape report `rect`. For layout math such as visible spans and safe areas, use the `display_shape` library documented in `lib/display_shape.md`.

`get_camera_paths()` queries the board camera only. The camera must already be initialized by the firmware; this call does not initialize it. Unsupported or uninitialized cameras return `nil, err`. Use `camera.list_devices()` to discover available capture devices, including external cameras.

This module only reads information. Use `display`, `lvgl`, `audio`, `camera`, `image`, or the appropriate sensor module to access hardware.

## Example

```lua
local board_manager = require("board_manager")

local info = assert(board_manager.get_board_info())
print(info.name, info.chip, info.version)

local shape = board_manager.get_display_shape()
print(shape.shape, shape.corner_radius)

local orient = board_manager.get_orientation()
if orient and orient.imu then
    print("IMU +X:", orient.imu.x, "+Y:", orient.imu.y, "+Z:", orient.imu.z)
end
if orient and orient.camera then
    print("Camera align:", orient.camera.facing, orient.camera.rotation, orient.camera.mirror_x)
end

local paths, err = board_manager.get_camera_paths()
if paths then
    print(paths.dev_path)
else
    print(err)
end
```
