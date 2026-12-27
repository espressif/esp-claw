# Lua Board Manager

`board_manager` provides board metadata and camera paths.

## API

| Function | Purpose |
| --- | --- |
| `board_manager.get_board_info()` | Return `{ name, chip, version, description, manufacturer }` or `nil, err`. |
| `board_manager.get_camera_paths()` | Return `{ dev_path, meta_path? }` or `nil, err`. |
| `board_manager.get_display_shape()` | Return `{ shape, corner_radius }` (`"rect"`, `"rounded_rect"`, `"circle"`). |
| `board_manager.get_orientation()` | Return `{ imu?, camera? }` aligned to `display_rhs` or `nil, err`. |

`board_manager.get_orientation()` returns calibrated board orientation metadata relative to the upright display right-handed frame `display_rhs` (`+X` right, `+Y` up, `+Z` out of the screen toward the viewer), or `nil, err` (`ESP_ERR_NOT_SUPPORTED`) when unavailable:
- `imu`: `{ frame = "display_rhs", x, y, z }`, where `x`, `y`, and `z` are signed raw IMU axes (`"+x"`, `"-x"`, `"+y"`, `"-y"`, `"+z"`, `"-z"`) forming a right-handed basis aligned with display `+X/+Y/+Z`.
- `camera`: `{ rotation, mirror_x, facing }`, where `rotation` (`0`, `90`, `180`, `270`) is the clockwise angle, `mirror_x` (boolean) is the post-rotation horizontal mirror needed to align raw camera frames with the upright display, and `facing` is `"back"`, `"front"`, or `"external"`.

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
