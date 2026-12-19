# Lua Camera

Use `local camera = require("camera")` to discover capture devices, probe device capabilities, open independent `camera.stream` handles, and read `image.frame` objects.

## API

| Function | Purpose |
| --- | --- |
| `camera.list_devices()` | Return available capture devices with paths, sources, and capabilities. |
| `camera.probe(dev_path)` | Inspect supported formats, sizes, frame rates, and controls without starting capture. |
| `camera.open(dev_path, opts?)` | Open a `camera.stream` handle; return `cam` or `nil, err`. |
| `cam:read(timeout_ms?)` | Wait for and return the next `image.frame`, or `nil, err`. |
| `cam:try_read()` | Return a ready `image.frame` without waiting, `nil` if empty, or `nil, err`. |
| `cam:start()`, `cam:stop()` | Start or stop streaming without closing the device handle. |
| `cam:reconfigure(opts)` | Reconfigure resolution, format, fps, buffer count, or policy while no frames are held. |
| `cam:get_control(name)`, `cam:set_control(name, value)` | Read or update a supported V4L2 control (e.g. `vflip`, `hmirror`, `exposure`). |
| `cam:list_controls()` | Return a `{ [name] = desc }` map of supported controls and their valid ranges. |
| `cam:info()` | Return `{ path, width, height, format, fps, buffers, policy, state, borrowed_frames }`. |
| `cam:stats()` | Return `{ captured, dropped, errors, timeouts }`. |
| `cam:close()` | Detach and release the stream (or automatically via Lua `<close>`). |

## Import

```lua
local camera = require("camera")
```

## Error handling and lifetime

- Programming errors (wrong argument types, out-of-range numbers, unknown option keys, unknown control names, or calling methods on a closed stream) raise Lua errors.
- Runtime and hardware conditions (`"not_found"`, `"busy"`, `"unsupported"`, `"no_mem"`, `"timeout"`, `"disconnected"`, `"driver_error"`) return `nil, { code = string, message = string }`.
- `camera.open()` returns a managed `camera.stream` handle that supports Lua 5.4 `<close>`, garbage collection, and automatic VM-exit cleanup.
- `camera.stream` is a first-class wait source and can be passed directly to `wait.any({ cam, ... }, timeout_ms)`.
- Each frame returned by `cam:read()` or `cam:try_read()` holds a driver buffer. Release frames promptly with `<close>`, `frame:release()`, or `frame:send(sender)`.
- `frame:info().timestamp_us` uses the V4L2 buffer timestamp when populated by the driver, falling back to monotonic `esp_timer_get_time()` at dequeue time.

```lua
local camera = require("camera")
local devices = camera.list_devices()
assert(#devices > 0, "no camera")

local cam <close> = assert(camera.open(devices[1].path, {
    width = 640,
    height = 480,
    format = { "JPEG", "RGBP", "UYVY" },
    nearest = true,
    buffers = 1,
    settle = 3,
}))
local frame <close> = assert(cam:read(3000))
```

## Discover and probe devices

### `camera.list_devices()`

Returns an array of currently available capture devices:

```lua
{
  {
    path = string,
    source = "mipi_csi" | "dvp" | "spi" | "usb_uvc" | "unknown",
    removable = boolean,
    capabilities = integer,
  },
  -- ...
}
```

### `camera.probe(dev_path)`

Opens `dev_path` briefly without allocating DMA buffers or starting capture, and returns `{ formats, controls }` or `nil, err` (returns `code = "busy"` if `dev_path` is already open):

- `formats`: array of `{ format, description, compressed, emulated, sizes, size_range? }`, where each `sizes` entry is `{ w, h, fps? }`.
- `controls`: map of control name to `{ type = "bool" | "int", default, min?, max?, step? }`.

## Open and configure streams

### `camera.open(dev_path [, opts])`

Opens `dev_path` and returns `cam` or `nil, err`. All non-removable onboard sensors share the exclusive `"device:camera"` hardware lease, while independent onboard + USB UVC (or multiple UVC) cameras can run concurrently.

`opts` is optional and accepts only:

- `width`, `height`: target dimensions (`0` or omitted keeps device default).
- `format`: array of up to 16 four-character FOURCC strings in priority order, e.g. `{ "UYVY", "RGBP", "JPEG" }`.
- `nearest`: boolean; snaps non-zero `width`/`height` to the closest advertised size.
- `fps`: integer `0..240`; requests capture frame rate when supported by the driver.
- `buffers`: integer `1..8`; number of V4L2 capture buffers (defaults to firmware setting, typically `2`). Use `1` for single-shot stills to save memory, or `2+` for streaming.
- `policy`: `"latest"` (default, keeps only the newest unread frame and drops stale ones) or `"fifo"` (preserves every captured frame until buffers fill).
- `settle`: integer `0..16` (default `0`); initial valid frames discarded in the background after starting capture. Use `0` for fast live preview startup, or `3` for one-shot auto-exposure settling.
- `controls`: table of initial control values applied after negotiation, e.g. `{ vflip = false, hmirror = false }`.
- `start`: boolean (default `true`); set `false` to open in `"configured"` state before calling `cam:start()`.

### `cam:reconfigure(opts)`

Reconfigures `width`, `height`, `format`, `nearest`, `fps`, `buffers`, `policy`, `settle`, and/or `controls` on an open stream. Updating only `policy`, `settle`, or `nearest` applies in-place without stopping capture or reallocating buffers; changing resolution, format, fps, buffer count, or controls restarts the stream and requires all held `image.frame` objects to be released first (returns `nil, { code = "busy" }` otherwise). If reconfiguration recovers from `"faulted"` state, the stream finishes in `"configured"` state and resumes when `cam:start()` is called.

### `cam:close()`

Stops streaming and detaches the calling VM handle immediately. Any outstanding `image.frame` (including frames transferred to another VM via `frame:send()`) keeps the underlying capture buffers valid until the last frame is released, after which the driver device and hardware lease are released automatically.

## Capture frames and controls

- `cam:read([timeout_ms])`: waits up to `timeout_ms` ms (default `5000`; `0` polls once without waiting) and returns `frame` or `nil, err`. Interruptible on job cancellation or deadline.
- `cam:try_read()`: non-blocking read; returns `frame`, `nil` when no frame is ready, or `nil, err` on hardware error/disconnect.
- `cam:start()` / `cam:stop()`: starts or stops capture without releasing the device handle.
- `cam:list_controls()` / `cam:get_control(name)` / `cam:set_control(name, value)`: inspects (as a `{ [name] = desc }` map), reads, and writes supported controls (`vflip`, `hmirror`, `brightness`, `contrast`, `saturation`, `hue`, `gain`, `auto_gain`, `exposure`, `auto_exposure`, `awb`, `white_balance_temp`, `sharpness`, `jpeg_quality`).
- `cam:info()`: returns `{ path, width, height, format, fps, buffers, policy, state, borrowed_frames }`.
- `cam:stats()`: returns `{ captured, dropped, errors, timeouts }`.

## Example: capture and save a JPEG

```lua
local camera = require("camera")
local image = require("image")
local storage = require("storage")

local devices = camera.list_devices()
assert(#devices > 0, "no camera available")
local cam <close> = assert(camera.open(devices[1].path, {
    width = 640,
    height = 480,
    format = { "JPEG", "RGBP", "UYVY" },
    nearest = true,
    buffers = 1,
    settle = 3,
}))

local frame <close> = assert(cam:read(3000))
assert(image.save_file(storage.join_path(storage.get_root_dir(), "capture.jpg"), frame))
```
