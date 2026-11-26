# Lua Image

## Move a frame between jobs

A sole live view may call `frame:send(sender)` with a sender from `thread.ipc.open(job_id)`. Queue admission transfers the native descriptor and invalidates the sending view. On failure the sender retains the frame and can release or retry it. The receiving job waits for `"inbox"`, then uses `local frame <close> = assert(image.receive_frame())`. The payload stays in its original storage. Closing the endpoint releases undispatched frames. Release converted or shared views before moving a frame.

The [device relay test](test/image_ipc_relay.lua) loads a 640 × 480 JPEG twice and circulates the two frames between independent jobs. Start the test with an unlimited root timeout and pass the image path as `args.jpeg`. The default run offers 20 round trips per second for ten minutes. The result includes completed round trips, elapsed time and queue high-water marks. Validation firmware can register the [test frame probe](test_host/frame_probe.c) as `frame_probe` and set `args.probe=true` to check the original address and length after every transfer.

Shared image type and conversion helpers for Lua. Frames produced by `camera` or `image.load_file()` are `image.frame` objects that can be passed to `display` and `vision`.

## How to call
- `local image = require("image")`
- `image.convert(frame, format)` returns an `image.frame` in the requested
  `image.*` format.
- `image.resize(frame, opts)` returns a new, independent `image.frame` scaled
  to `opts.width` x `opts.height`. See "Example: resize" below.
- `image.crop(frame, opts)` and `image.rotate(frame, angle[, opts])` return a new,
  independent `image.frame`. See "Example: crop and rotate" below.
- `image.load_file(path)` reads an image file and returns an `image.frame`.
- `image.save_file(path, frame)` saves a frame using the format implied by the
  file suffix. It returns no values on success.
- Invalid arguments and image I/O failures raise Lua errors.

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
    local frame <close> = camera.get_frame(1000)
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
`opts.width` x `opts.height`. Optional `opts.format` selects the output
(`image.RGB565` or `image.GRAY8` only; defaults to RGB565, or GRAY8 when the
source is already gray). Optional `opts.filter` is `"nearest"` (default) or
`"bilinear"`. Output dimensions follow the same 1920 x 1080 pixel cap as
conversion.

```lua
local image = require("image")
local storage = require("storage")

do
    local small <close> = image.resize(frame, { width = 96, height = 96 })

    local probe <close> = image.resize(frame, {
        width  = 64,
        height = 64,
        format = image.GRAY8,
        filter = "bilinear",
    })

    local thumb <close> = image.resize(frame, { width = 160, height = 120 })
    local jpeg  <close> = image.convert(thumb, image.JPEG)
    image.save_file(storage.join_path(storage.get_root_dir(), "thumb.jpg"), jpeg)
end
```

On chips with a PPA (ESP32-P4, ESP32-S31), `filter = "bilinear"` runs on the PPA when both scale ratios are
exact multiples of 1/16 (for example 640 × 480 to 320 × 240). Other ratios, the
default `"nearest"` filter and RGB-to-gray output use the CPU.

## Example: crop and rotate

`image.crop(frame, opts)` copies the `opts.width` × `opts.height` rectangle
whose top-left corner is `opts.x`, `opts.y` (both default to 0). The rectangle
must lie inside the frame.

`image.rotate(frame, angle[, opts])` rotates clockwise. `angle` must be a
multiple of 90 and may be negative, so `-90` turns the image counter-clockwise.
Width and height swap for 90 and 270 degrees.

Both accept `opts.format` with the same rules as `image.resize`. On chips with
a PPA the original buffer is converted, cropped and rotated in one pass. JPEG
sources, RGB-to-gray output and YUV 4:2:2 crops with an odd `x` or `width` are
first converted as a whole frame to the output format; that conversion is cached
on the source frame until it is released, and the PPA (or the CPU without one)
then crops and rotates it. On a 16 MB PSRAM board, release full-frame results
promptly when working at 1280 × 720.

```lua
local camera = require("camera")
local image = require("image")

do
    local frame <close> = camera.get_frame(1000)
    local square <close> = image.crop(frame, { x = 80, y = 0, width = 480, height = 480 })
    local upright <close> = image.rotate(square, 90)

    -- 2x digital zoom: crop the centre, then scale it back up.
    local centre <close> = image.crop(frame, { x = 160, y = 120, width = 320, height = 240 })
    local zoom <close> = image.resize(centre, { width = 640, height = 480, filter = "bilinear" })
end
```

## `image.load_file`

```lua
local display = require("display")
local image   = require("image")
local storage = require("storage")
local screen <close> = display.open()
local info = screen:info()

do
    local frame <close> = image.load_file(storage.join_path(storage.get_root_dir(), "picture.jpg"))
    local rgb565 <close> = image.convert(frame, image.RGB565)
    screen:begin()
    screen:image(0, 0, rgb565, {
        mode = "contain",
        width = info.width,
        height = info.height,
    })
    screen:present()
    image.save_file(storage.join_path(storage.get_root_dir(), "copy.jpg"), frame)
end
```

`load_file()` and `save_file()` support `.jpg`, `.jpeg`, and `.png`, with
case-insensitive suffixes. JPEG loads report `pixel_format = "JPEG"`. PNG loads
report `pixel_format = "RGB3"` (RGB888), including for grayscale, palette, and
interlaced images. PNG decoding discards alpha, preserves RGB values, and scales
16-bit samples to 8 bits.

PNG reads use the runtime's SYSTEM and DATA path permissions. PNG saves create
a new file in writable DATA and raise an error if the path already exists.
The RGB PNG uses lossless DEFLATE storage blocks. YUV and JPEG/MJPEG frames are
converted to RGB before writing.

```lua
local image = require("image")
local storage = require("storage")

local root = storage.get_root_dir()
local frame <close> = image.load_file(storage.join_path(root, "picture.png"))
image.save_file(storage.join_path(root, "copy.png"), frame)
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

Use camera resolutions and file sizes that fit the available memory budget, and release all `image.frame` views promptly.

## Example: snapshot to disk

```lua
local camera         = require("camera")
local image          = require("image")
local storage        = require("storage")

do
    local frame <close> = camera.get_frame(3000)
    image.save_file(storage.join_path(storage.get_root_dir(), "snapshot.jpg"), frame)
end
```
