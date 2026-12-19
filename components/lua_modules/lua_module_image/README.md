# Lua Image

The `image` module provides shared frames and image conversion helpers through `local image = require("image")`.

## API

| Function | Purpose |
| --- | --- |
| `image.convert(frame, format)` | Return a new frame in the requested pixel format. |
| `image.resize(frame, opts)` | Return an independently scaled frame, optionally cropped. |
| `image.crop(frame, opts)` | Return a frame containing the selected rectangle. |
| `image.rotate(frame, angle, opts?)` | Return a frame rotated clockwise by a multiple of 90 degrees. |
| `image.flip(frame, mode, opts?)` | Return a frame mirrored horizontally, vertically, or both. |
| `image.transform(frame, opts)` | Combine cropping, scaling, rotation, mirroring, and format conversion. |
| `image.load_file(path)` | Load a JPEG or PNG file as a frame. |
| `image.save_file(path, frame)` | Save a frame; return file metadata or `nil, {code, message}`. |
| `image.receive_frame()` | Receive a transferred frame from the current job's inbox. |
| `frame:info()` | Return dimensions, byte count, pixel format, timestamp, and validity. |
| `frame:data()` | Copy frame bytes into a Lua string. |
| `frame:release()` | Release this frame view. |
| `frame:send(sender)` | Transfer the frame to another job through an IPC sender. |
| `image.RGB565`, `image.RGB565_BE`, `image.RGB888`, `image.BGR888`, `image.GRAY8`, `image.YUYV`, `image.UYVY`, `image.JPEG`, `image.MJPEG` | Pixel format constants for conversion. |

## Move a frame between jobs

A sole live view may call `frame:send(sender)` with a sender from `thread.ipc.open(job_id)`. Queue admission transfers the native descriptor and invalidates the sending view. On failure the sender retains the frame and can release or retry it. The receiving job waits for `"inbox"`, then uses `local frame <close> = assert(image.receive_frame())`. The payload stays in its original storage. Closing the endpoint releases undispatched frames. Release converted or shared views before moving a frame.

Shared image type and conversion helpers for Lua. Frames produced by `camera` or `image.load_file()` are `image.frame` objects that can be passed to `ctx:drawImage()` on a `display` 2D context, or to `lvgl` and `vision` APIs.

## How to call
- `local image = require("image")`
- `image.convert(frame, format)` returns an `image.frame` in the requested
  `image.*` format.
- `image.resize(frame, opts)` returns a new, independent `image.frame` scaled
  to `opts.width` x `opts.height` (with optional `opts.crop` to crop and scale
  in one pass without allocating an intermediate cropped frame). See
  "Example: resize" below.
- `image.crop(frame, opts)`, `image.rotate(frame, angle[, opts])`, and
  `image.flip(frame, mode[, opts])` return a new, independent `image.frame`.
  `image.transform(frame, opts)` combines crop, scale, rotation, mirror, and
  format conversion in one pass. See "Example: crop, rotate, flip and
  transform" below.
- `image.load_file(path)` reads an image file and returns an `image.frame`.
- `image.save_file(path, frame)` saves a frame using the format implied by the
  file suffix, replacing any existing file. It returns
  `{path,mime_type,width,height,bytes}` on success and `nil,{code,message}` on
  failure; codes are `invalid_args` (unsupported suffix), `path_denied`,
  `invalid_state` (released frame), `no_memory`, `too_large`,
  `not_supported` and `write_failed`. Job cancellation or deadline expiry during file encoding raises the [job termination error](../../runtime/claw_lua_runtime/README.md#job-termination).
- Other invalid arguments and image read failures raise Lua errors.

## Format constants

Use these constants with `image.convert(frame, format)`:

| Constant | Output format |
|---|---|
| `image.RGB565` | RGB565 little-endian |
| `image.RGB565_BE` | RGB565 big-endian |
| `image.RGB888` | RGB888 |
| `image.BGR888` | BGR888 |
| `image.GRAY8` | 8-bit grayscale |
| `image.YUYV` | YUV 4:2:2 packed |
| `image.UYVY` | YUV 4:2:2 packed (swapped) |
| `image.JPEG` | JPEG still |
| `image.MJPEG` | Motion-JPEG frame |

## Frame type: `image.frame`

An `image.frame` is a Lua-visible image view. Methods:

- `frame:info()` returns `{ width, height, bytes, pixel_format, timestamp_us, valid }`
- `frame:data()` copies the buffer into a Lua string (slow, allocates)
- `frame:release()` releases this view; it can no longer be read or drawn

Release happens automatically when the variable is declared with the Lua 5.4+
`<close>` attribute or when it is collected by GC, but explicit `<close>` is the
recommended style:

```lua
do
    local devices = camera.list_devices()
    local cam <close> = assert(camera.open(devices[1].path))
    local frame <close> = assert(cam:read(1000))
    -- ... use frame ...
end
-- frame is already released here
```

Releasing the source frame does not invalidate converted views that are still alive. Release every view of a camera frame promptly so capture can continue.

## Pixel format names

`frame:info().pixel_format` is a 4-character FOURCC string. The image module
understands these tokens:

| Token | Meaning |
|---|---|
| `RGBP` | RGB565 little-endian |
| `RGBR` | RGB565 big-endian |
| `RGB3` | RGB888 |
| `BGR3` | BGR888 |
| `GREY` / `Y800` | 8-bit grayscale |
| `YUYV` | YUV 4:2:2 packed |
| `UYVY` | YUV 4:2:2 packed (swapped) |
| `JPEG` | JPEG still |
| `MJPG` | Motion-JPEG frame |

Consumers request the format they need; scripts usually pass the frame object directly.

## Example: convert a frame

```lua
local image = require("image")

do
    local gray <close> = image.convert(frame, image.GRAY8)
    local jpeg <close> = image.convert(frame, image.JPEG)
end
```

The converted result is a new `image.frame` view. Release views with `<close>`, `frame:release()`, or GC.

## Example: resize

`image.resize(frame, opts)` returns a new, independent `image.frame` at
`opts.width` x `opts.height`. Optional `opts.crop = { x?, y?, width, height }`
(`x` and `y` default to 0) scales only that rectangle in one pass without
allocating an intermediate cropped frame. Optional `opts.format` selects the
output (`image.RGB565` or `image.GRAY8` only; defaults to RGB565, or GRAY8 when
the source is already gray). Optional `opts.filter` is `"nearest"` (default) or
`"bilinear"`. Output dimensions follow the same 1920 x 1080 pixel cap as
conversion.

```lua
local image = require("image")
local storage = require("storage")

do
    local small <close> = image.resize(frame, { width = 96, height = 96 })

    local probe <close> = image.resize(frame, {
        crop   = { x = 80, y = 0, width = 480, height = 480 },
        width  = 64,
        height = 64,
        format = image.GRAY8,
        filter = "bilinear",
    })

    local thumb <close> = image.resize(frame, { width = 160, height = 120 })
    local jpeg  <close> = image.convert(thumb, image.JPEG)
    assert(image.save_file(storage.join_path(storage.get_root_dir(), "thumb.jpg"), jpeg))
end
```

On chips with a PPA (ESP32-P4, ESP32-S31), `filter = "bilinear"` uses hardware acceleration when the alignment, format, and 1/16 scale rules below hold; otherwise the CPU path runs without an intermediate cropped frame.

## Example: crop, rotate, flip and transform

`image.crop(frame, opts)` copies the `opts.width` × `opts.height` rectangle
whose top-left corner is `opts.x`, `opts.y` (both default to 0). The rectangle
must lie inside the frame.

`image.rotate(frame, angle[, opts])` rotates clockwise. `angle` must be a
multiple of 90 and may be negative, so `-90` turns the image counter-clockwise.
Width and height swap for 90 and 270 degrees.

`image.flip(frame, mode[, opts])` mirrors an image where `mode` is
`"horizontal"`, `"vertical"`, or `"both"`.

`image.transform(frame, opts)` combines crop, scale, rotation, mirror, and format
conversion in one pass without creating intermediate cropped or rotated frames.
Optional fields in `opts`:

- `crop`: `{ x?, y?, width, height }` rectangle inside the source frame (defaults to the full frame).
- `rotate`: clockwise angle in multiples of 90 degrees (defaults to `0`).
- `width`, `height`: final output dimensions after rotation (must be provided together; defaults to the cropped size with `width`/`height` swapped for 90/270 degrees).
- `flip_x`, `flip_y`: booleans mirroring horizontally / vertically in the final post-rotation output coordinate space (both default to `false`).
- `filter`: `"nearest"` (default) or `"bilinear"`.
- `format`: `image.RGB565` or `image.GRAY8`.

The effective transform order is `crop -> scale -> rotate -> flip_x / flip_y`.

```lua
local camera = require("camera")
local image = require("image")

do
    local devices = camera.list_devices()
    local cam <close> = assert(camera.open(devices[1].path))
    local frame <close> = assert(cam:read(1000))
    local square <close> = image.crop(frame, { x = 80, y = 0, width = 480, height = 480 })
    local upright <close> = image.rotate(square, 90)
    local mirrored <close> = image.flip(upright, "horizontal")

    -- Single-pass 2x digital zoom + 90-degree rotation + horizontal mirror:
    local view <close> = image.transform(frame, {
        crop   = { x = 160, y = 120, width = 320, height = 240 },
        rotate = 90,
        width  = 480,
        height = 640,
        flip_x = true,
        filter = "bilinear",
    })
end
```

## PPA alignment and CPU fallback

On chips with a Pixel-Processing Accelerator (ESP32-P4, ESP32-S31), `convert()`, `resize()`, `crop()`, `rotate()`, `flip()`, and `transform()` automatically use hardware SRM acceleration when all of the following hold, and fall back seamlessly to the CPU otherwise:

- **Direct input formats**: `RGB565`, `RGB565_BE`, `RGB888`, `BGR888`, `GRAY8`, `YUYV`, and `UYVY`. `JPEG`/`MJPEG` sources are decoded transiently on CPU fallback (without caching an extra `RGB565` full frame on the source); use `image.convert()` first when reusing a decoded `RGB565` buffer on the PPA.
- **Output formats**: `RGB565`, `BGR888` (via `convert()`), and `GRAY8` (`GRAY8` source only; `RGB -> GRAY8` color matrix runs on CPU so global PPA coefficients stay untouched).
- **Filter**: scaled operations use PPA only with `filter = "bilinear"`; unscaled `crop`/`rotate`/`flip` and `filter = "nearest"` always use `"nearest"` CPU semantics.
- **Scale ratio**: both input-to-output scale ratios (before 90/270 axis swap) must be exact multiples of `1/16` in the range `[1/16, 256)`. Non-`1/16` ratios (such as `32x16` to `10x10`) fall back to the CPU.
- **YUV 4:2:2 even geometry**: for `YUYV` and `UYVY` inputs, `source.width`, `crop.x`, and `crop.width` must all be even.
- **Memory alignment**: PPA output buffers are allocated 64-byte DMA/cache-line aligned in internal or PSRAM memory; when a board enables flash encryption / strict MSPI DMA2D external-RAM alignment (which rejects PPA SRM on PSRAM buffers), the driver rejects the PPA transaction and falls back to the CPU.
- **Caching vs. single-pass allocation**: `image.resize()`, `image.crop()`, `image.rotate()`, `image.flip()`, and `image.transform()` perform fused `crop + scale + rotate + flip` without allocating an intermediate cropped or rotated frame, and release any transient CPU source conversion right after producing the output instead of pinning it on the source frame. On a 16 MB PSRAM board, release full-frame results promptly when working at 1280 × 720.

## `image.load_file`

```lua
local display = require("display")
local image   = require("image")
local storage = require("storage")
local screen <close> = assert(display.open())
local ctx = screen:getContext("2d")

local function contain(src_w, src_h, w, h)
    local dw, dh = w, h
    if w * src_h <= h * src_w then
        dh = math.max(1, w * src_h // src_w)
    else
        dw = math.max(1, h * src_w // src_h)
    end
    return (w - dw) // 2, (h - dh) // 2, dw, dh
end

do
    local frame <close> = image.load_file(storage.join_path(storage.get_root_dir(), "picture.jpg"))
    local rgb565 <close> = image.convert(frame, image.RGB565)
    local info = rgb565:info()
    local dx, dy, dw, dh = contain(info.width, info.height, screen.width, screen.height)
    screen:beginFrame()
    ctx:drawImage(rgb565, dx, dy, dw, dh)
    screen:endFrame()
    assert(image.save_file(storage.join_path(storage.get_root_dir(), "copy.jpg"), frame))
end
```

`load_file()` and `save_file()` support `.jpg`, `.jpeg`, and `.png`, with
case-insensitive suffixes. JPEG loads report `pixel_format = "JPEG"`. PNG loads
report `pixel_format = "RGB3"` (RGB888), including for grayscale, palette, and
interlaced images. PNG decoding discards alpha, preserves RGB values, and scales
16-bit samples to 8 bits.

Reads use the runtime's SYSTEM and DATA path permissions; saves need a writable
DATA path. A failed save removes its partial output, so an overwritten file is
lost. The RGB PNG uses lossless DEFLATE storage blocks and streams one row at a
time (including even-width `YUYV` / `UYVY` sources); JPEG/MJPEG sources are
decoded before PNG writing. JPEG saves store JPEG/MJPEG frames as is and stream
other frames (`RGB565`, `RGB565_BE`, `RGB888`, `BGR888`, `GRAY8`, and even-width
`YUYV` / `UYVY`) through a baseline encoder at quality 80 without a full-frame
copy. Output is limited to 8 MiB.

```lua
local image = require("image")
local storage = require("storage")

local root = storage.get_root_dir()
local frame <close> = image.load_file(storage.join_path(root, "picture.png"))
assert(image.save_file(storage.join_path(root, "copy.png"), frame))
```

## Resource limits

This module is designed for MCU-class devices and rejects oversized images
before conversion:

- JPEG files loaded from disk are limited to 4 MiB.
- PNG files are limited to 8 MiB and each PNG dimension is limited to 4096 pixels.
- Decoded or converted frames are limited to 1920 × 1080 total pixels. PNG
  decoding allocates three bytes per output pixel in PSRAM.
- Conversions and JPEG encoding may allocate additional buffers. PNG saves stream
  one output row at a time.
- Frame and conversion buffers live outside the job's Lua allocation budget. Each
  allocation must leave a firmware-configured reserve free for the system
  (512 KiB on boards with PSRAM by default); otherwise the job collects its garbage once to free
  unreachable frames, then the operation fails with `ESP_ERR_NO_MEM`
  (`no_memory` from `image.save_file`). Allocations also advance the garbage
  collector, so frames dropped in a loop are reclaimed without waiting for the
  Lua heap to grow.

Use camera resolutions and file sizes that fit the available memory budget, and release all `image.frame` views promptly.

## Example: snapshot to disk

```lua
local camera         = require("camera")
local image          = require("image")
local storage        = require("storage")

do
    local devices = camera.list_devices()
    local cam <close> = assert(camera.open(devices[1].path, { buffers = 1, settle = 3 }))
    local frame <close> = assert(cam:read(3000))
    assert(image.save_file(storage.join_path(storage.get_root_dir(), "snapshot.jpg"), frame))
end
```
