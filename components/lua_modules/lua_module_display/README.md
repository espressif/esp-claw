# `display` Lua API

Draw on the built-in screen or an offscreen canvas through `local display = require("display")`.

## API

| Function | Purpose |
| --- | --- |
| `display.open()` | Open the screen for this job; return `screen` or `nil, err`. |
| `display.status()` | Return the current screen ownership state and optional job ID. |
| `screen:getContext("2d")`, `screen:info()` | Get the drawing context or screen details. |
| `screen:beginFrame(options?)`, `screen:endFrame(options?)` | Start and present a frame; return timing and redraw status, then whether pixels were sent. |
| `screen:poll(timeout_ms?)`, `screen:events()` | Wait for one touch event or iterate queued events. |
| `screen:screenshot()` | Copy the last completed frame as an `image.frame`, or return `nil, err`. |
| `screen:stats()`, `screen:profile(enabled)` | Read frame statistics or toggle draw timing. |
| `screen:close()` | Release screen ownership. |
| `display.OffscreenCanvas(width, height, options?)` | Create an offscreen canvas. |
| `canvas:getContext("2d")`, `canvas:info()`, `canvas:close()` | Get its context or details, or release its pixels. |
| `ctx:save()`, `ctx:restore()` | Push or restore drawing state. |
| `ctx:translate(x, y)`, `ctx:scale(x, y?)`, `ctx:rotate(angle)` | Change the coordinate transform. |
| `ctx:transform(a, b, c, d, e, f)`, `ctx:setTransform(a, b, c, d, e, f)`, `ctx:resetTransform()` | Multiply, replace, or reset the transform. |
| `ctx:getTransform()`, `ctx:toUser(x, y)` | Read the transform or map a screen point to user coordinates. |
| `ctx:fillRect(x, y, w, h)`, `ctx:strokeRect(x, y, w, h)`, `ctx:clearRect(x, y, w, h)` | Fill, outline, or clear a rectangle. |
| `ctx:fillCircle(x, y, radius)`, `ctx:strokeCircle(x, y, radius)` | Fill or outline a circle. |
| `ctx:fillRoundRect(x, y, w, h, radius)`, `ctx:strokeRoundRect(x, y, w, h, radius)` | Fill or outline a rounded rectangle. |
| `ctx:strokeArc(x, y, radius, startAngle, endAngle, counterclockwise?)`, `ctx:line(x0, y0, x1, y1)` | Draw an arc or line. |
| `ctx:fillTriangle(x1, y1, x2, y2, x3, y3)`, `ctx:fillPolygon(points)` | Fill a triangle or polygon. |
| `ctx:fillShadow(x, y, w, h, radius, blur)` | Draw a blurred rounded shadow. |
| `display.Path2D()` | Create a reusable path. |
| `ctx:beginPath()`, `ctx:moveTo(x, y)`, `ctx:lineTo(x, y)` | Start or extend the current path. |
| `ctx:quadraticCurveTo(cpx, cpy, x, y)`, `ctx:bezierCurveTo(cp1x, cp1y, cp2x, cp2y, x, y)` | Add curves to the current path. |
| `ctx:arc(x, y, radius, startAngle, endAngle, counterclockwise?)`, `ctx:rect(x, y, w, h)`, `ctx:roundRect(x, y, w, h, radius)`, `ctx:closePath()` | Add shapes or close the current path. |
| `ctx:fill(path?)`, `ctx:stroke(path?)`, `ctx:clip(path?)` | Fill, outline, or clip with a path. |
| `path:moveTo(x, y)`, `path:lineTo(x, y)`, `path:quadraticCurveTo(cpx, cpy, x, y)`, `path:bezierCurveTo(cp1x, cp1y, cp2x, cp2y, x, y)` | Add lines or curves to a reusable path. |
| `path:arc(x, y, radius, startAngle, endAngle, counterclockwise?)`, `path:rect(x, y, w, h)`, `path:roundRect(x, y, w, h, radius)`, `path:closePath()` | Add shapes or close a reusable path. |
| `ctx:createLinearGradient(x0, y0, x1, y1)`, `ctx:createRadialGradient(x0, y0, r0, x1, y1, r1)` | Create a color gradient. |
| `gradient:addColorStop(offset, color)` | Add a stop to a gradient. |
| `display.loadFont(family, path)` | Load a font face, or return `nil, err`. |
| `face:close()` | Release a loaded font face. |
| `ctx:fillText(text, x, y)`, `ctx:measureText(text)` | Draw a line of text or return its metrics. |
| `ctx:fillTextBox(text, x, y, options?)`, `ctx:measureTextBox(text, options?)` | Draw or measure wrapped text. |
| `ctx:drawImage(source, dx, dy)`, `ctx:drawImage(source, dx, dy, dw, dh)`, `ctx:drawImage(source, sx, sy, sw, sh, dx, dy, dw, dh)` | Draw an image at natural size, scaled, or cropped. |
| `ctx:blit(x, y, bytes, options)` | Draw raw pixels. |
| `display.Mat4()` | Create an identity 4×4 matrix. |
| `matrix:identity()`, `matrix:multiply(a, b)`, `matrix:translate(x, y, z)`, `matrix:rotate(angle, ax, ay, az)`, `matrix:scale(sx, sy, sz?)` | Build a 3D transform. |
| `matrix:perspective(fovy, aspect, near, far)`, `matrix:lookAt(eyeX, eyeY, eyeZ, targetX, targetY, targetZ, upX, upY, upZ)`, `matrix:transform(x, y, z)` | Set a projection or view, or transform a point. |
| `display.Mesh(spec)` | Create a reusable mesh from vertex data. |
| `display.DepthBuffer(width, height)`, `depth:clear()` | Create or reset a depth buffer. |
| `ctx:drawMesh(mesh, options)` | Draw a mesh and return the triangle count. |

## Overview

`display` is an immediate-mode drawing API for the device's built-in screen, modeled on the HTML Canvas 2D API. Use it to render games, dashboards, camera overlays, and custom interfaces, from anti-aliased 2D shapes, soft shadows and vector text to offscreen canvases and depth-tested 3D meshes. It does not provide widgets or an external-screen API. One Lua job owns the screen at a time, and the returned screen must only be used by the Lua job that opened it.

Code written for HTML Canvas mostly carries over: draw through a context's properties and methods (`ctx.fillStyle = "#4080ff"`, `ctx:fillRect(...)`), with Lua's `:` method calls. The screen adds explicit frames, touch events, and fast shortcut methods; [Differences from HTML Canvas](#differences-from-html-canvas) lists what behaves differently.

Signatures below use `->` to show return values. Functions without `->` return no values.

## Quick start

```lua
local display = require("display")
local screen <close> = assert(display.open())
local ctx = screen:getContext("2d")

screen:beginFrame({ clear = "#101820" })
ctx.fillStyle = "#145a82"
ctx:fillRoundRect(12, 12, screen.width - 24, 60, 8)
ctx.font = "24px sans-serif"
ctx.fillStyle = "#ffffff"
ctx.textAlign = "center"
ctx.textBaseline = "middle"
ctx:fillText("hello", screen.width / 2, 42)
screen:endFrame()
while true do screen:poll(1000) end
```

The drawing sequence is always `beginFrame()` → draw with the context → `endFrame()`. The screen is released by `screen:close()`, Lua's `<close>` scope, or job exit. During a running job, dropping the Lua variable alone does not release it. Keep the screen open while its scene should remain visible.

The system exit gesture, a swipe up from the bottom edge, stops the job that owns the screen, like `thread.stop()`; the job cannot intercept it, and the screen is released as the job exits.

Errors follow one rule: conditions a correct program must expect at run time (the screen is busy, a font file is missing, no frame is ready for a screenshot) return `nil, { code, message }`; programming errors (invalid arguments or property values, invalid UTF-8, drawing outside a frame, using a closed object) raise Lua errors.

Option tables, properties, and methods accept only the documented names. An unknown name raises an error that suggests the equivalent name, such as `fill_rect` → `fillRect` or `begin` → `beginFrame`, or the closest valid name.

## Display or LVGL

`display` and `lvgl` complement each other; a job uses one of them to own the screen.

| Building | Use |
| --- | --- |
| Widgets, forms, settings, lists, scrolling, keyboards | `lvgl` |
| Games, animations, gauges, charts, data visualization, camera overlays | `display` |
| A widget interface with a custom-drawn area | `lvgl` owns the screen; draw the area into a `display.OffscreenCanvas` and show it with `picture:set_pixels(canvas)` |

An OffscreenCanvas does not need `display.open()`, so it works while `lvgl` owns the screen:

```lua
local lvgl, display = require("lvgl"), require("display")
lvgl.init()
local scr = lvgl.create_screen()
scr:set_style({ bg_color = "#101820" })
local slider = lvgl.slider(scr, { align = "bottom_mid", y = -16, w = 200, min = 0, max = 100, value = 0 })
local gauge = lvgl.image(scr, { align = "center", y = -16, w = 160, h = 160 })
scr:load()

local canvas <close> = display.OffscreenCanvas(160, 160, { format = "rgb565" })
local ctx = canvas:getContext("2d")
ctx.lineWidth = 12
ctx.lineCap = "round"
ctx.font = "32px sans-serif"
ctx.textAlign = "center"
ctx.textBaseline = "middle"
local function draw(value)
    ctx.fillStyle = "#101820"
    ctx:fillRect(0, 0, 160, 160)
    ctx.strokeStyle = "#30c060"
    ctx:strokeArc(80, 80, 64, 0.75 * math.pi, (0.75 + value * 0.015) * math.pi)
    ctx.fillStyle = "#ffffff"
    ctx:fillText(tostring(value), 80, 80)
    gauge:set_pixels(canvas)
end
slider:on("value_changed", function() draw(slider:get_value()) end)
draw(0)
lvgl.run()
-- Job termination releases LVGL through native module cleanup.
```

## Open and screen information

`display.open() -> screen | nil, err` opens the built-in screen for the calling job and takes no arguments. Background Apps cannot open it. `screen.width` and `screen.height` give its size in pixels.

A panel that lends its own switchable framebuffers is drawn into directly. Otherwise the screen allocates two framebuffers, so `endFrame()` returns once the frame is queued and it is sent to the panel while the next frame is drawn; when the second does not fit in memory, it uses one. With two framebuffers, `endFrame()` compares the drawn area with the image on the panel and sends only the pixels that changed, so redrawing a whole scene each frame costs bus time only where it differs.

Failure codes are `busy` (another job or the LVGL UI owns the screen; `open` does not wait), `no_memory`, and `not_supported` (a panel color depth other than 16 or 24 bits). A job releases the screen before it reports completion, so a parent can open it as soon as a child it waited for has finished. The drawing format follows the built-in screen's color depth. No panel byte-order configuration is needed.

`screen:info()` returns:

| Field | Meaning |
| --- | --- |
| `width`, `height` | Screen dimensions in pixels |
| `format` | Active drawing format: `"rgb565"` or `"rgb888"` |
| `buffers` | Framebuffers the screen draws through; panels that lend their own report their count |
| `framebufferBytes` | Bytes the screen allocated for framebuffers; `0` when it draws into the panel's own |
| `touch` | Whether the built-in screen has touch input |

`display.status()` returns `{ state, job_id }` without opening the screen. `state` is `available` (no exclusive owner), `busy` (a Lua screen or another exclusive session owns the display; `job_id` names the Lua owner when known), `not_started` (the display service has not started yet; `open()` starts it), or `unknown` (its lock could not be acquired). Check `lvgl.status()` separately for an LVGL owner. This is a snapshot and does not grant access. MCP exposes it through `lua.probe({topic="display"})`, which also reports `module_unavailable` if the display binding is disabled.

### Screenshot feedback

`screen:screenshot()` returns the last completed application frame as an `image.frame` (`RGBP` for RGB565 screens, `BGR3` for RGB888), with `timestamp_us` set to the capture time. Call it on the owning job after `endFrame()` and before the next `beginFrame()`; it does not read the physical panel. An unpresented or active frame returns `nil, detail` with `invalid_state`; a failed copy returns `no_memory`. The frame owns a copy of the framebuffer (`width * height * bytes_per_pixel`, 1.2 MB at 1024x600 RGB565) in PSRAM outside the job memory budget, so release it with `<close>` when done.

Save it with `image.save_file(path, frame)`: `.jpg` writes a JPEG at quality 80, usually tens of kilobytes, which suits sending the screen to a model or over MCP; `.png` uses lossless compression at level 3 by default. Pass `{ compression = 0 }` as the third argument to disable PNG compression. See the image module for its results and errors, and `examples/display_capture.lua` for a finite example:

```lua
local frame <close> = assert(screen:screenshot())
local saved = assert(image.save_file(storage.join_path(storage.get_root_dir(), "screen.jpg"), frame))
```

### Frame statistics and profiling

`screen:stats()` returns the latest frame statistics:

| Field | Meaning |
| --- | --- |
| `drawUs` | Time from the start of `beginFrame()` until `endFrame()` begins, including framebuffer synchronization, clearing, Lua scene work, and drawing |
| `presentUs` | Time spent in `endFrame()`: finding changed pixels, submitting them, and waiting for the previous frame still being sent |
| `syncUs` | Portion of `drawUs` spent bringing the drawing framebuffer up to the previous image |
| `diffUs` | Portion of `presentUs` spent finding the changed pixels; `0` when the frame was not compared: a full refresh, a single framebuffer, or a panel that lends its framebuffers |
| `dirtyPixels` | Pixels in the area the frame drew, or the whole screen for a full refresh |
| `dirtyRects` | Rectangles of that area |
| `submittedBytes` | Pixel bytes copied to the panel before byte-order conversion, after skipping unchanged pixels; `0` when the panel switches to the drawn framebuffer |
| `framebufferBytes` | Bytes the screen allocated for framebuffers |

A frame that draws nothing reports zero presentation time, rectangles, pixels, and submitted bytes. A compared frame that repeats the panel image submits zero bytes.

`screen:profile(enabled)` turns per-primitive draw timing on or off. While it is on, `stats()` also returns `cost`, measured from the latest `beginFrame()`, so read it after `endFrame()`. `cost` holds `{ us, calls }` for each category drawn in that frame, on the screen or on offscreen canvases: `clear` (`clearRect`), `shape` (`fillRect`, `strokeRect`, round rectangles, circles, `strokeArc`, `line`, triangles, polygons), `path` (`fill`, `stroke`), `shadow`, `text` (including measuring), `image` (`drawImage`, `blit`), and `mesh`. `cost.other.us` is the rest of `drawUs`: Lua scene logic, property assignments, framebuffer synchronization, and `beginFrame()` clearing. Timing adds a small cost to each draw call; turning it off restores the untimed methods.

`screen:close()` is safe to call more than once. Other screen and context methods raise an error after close.

## Frames

- `screen:beginFrame([{ clear = color, discard = false }]) -> dtMs, redraw` starts a frame. Omit `clear` to preserve the previous image. `discard = true` starts from undefined pixels instead, for frames that repaint the whole screen; with several framebuffers it skips copying the previous image into the one being drawn. Starting another frame before ending the current one is an error. `dtMs` is the time since the previous `beginFrame()` (`0` for the first frame), ready to drive animation. `redraw` is `true` when the frame starts from black instead of the previous image, as on the first frame or after a failed panel transfer; a scene that draws incrementally must then draw everything.
- `screen:endFrame([{ full = false }]) -> boolean` finishes the frame and returns `true` if pixels were submitted. A frame that draws nothing returns `false`, as does a compared frame that repeats the panel image; `full = true` requests a full-screen refresh without comparison. If presentation fails, the frame remains active so it can be retried or the screen can be closed; a failure to send a queued earlier frame is reported by the next `endFrame()`.
- Each `beginFrame()` resets the transform and clip, empties the `save()` stack, and clears the current path. Context properties such as `fillStyle` and `font` keep their values across frames.

Drawing on the screen's context, and its transform, clip, `save`, and `restore`, require an active frame. Property assignments, `measureText()`, `measureTextBox()`, `info()`, `stats()`, `poll()`, and `events()` do not.

## The 2D context

`canvas:getContext("2d") -> ctx` returns the drawing context of a screen or an OffscreenCanvas; every call returns the same context, and `ctx.canvas` refers back to its canvas. Only `"2d"` is supported.

Drawing state lives in context properties. Assignments are parsed once, and later draw calls use the parsed value:

| Property | Default | Values |
| --- | --- | --- |
| `fillStyle` | `"#000000"` | Color or gradient for fills and text |
| `strokeStyle` | `"#000000"` | Color or gradient for strokes and lines |
| `lineWidth` | `1` | Positive stroke width |
| `lineCap` | `"butt"` | Open line and path ends: `"butt"`, `"round"`, or `"square"` |
| `lineJoin` | `"miter"` | Corners: `"miter"`, `"round"`, or `"bevel"`; miters longer than four half-widths fall back to bevel |
| `globalAlpha` | `1` | `0..1`, multiplying the alpha of everything drawn |
| `font` | `"10px sans-serif"` | See [Text and fonts](#text-and-fonts) |
| `textAlign` | `"start"` | `"start"`, `"end"`, `"left"`, `"right"`, or `"center"` |
| `textBaseline` | `"alphabetic"` | `"top"`, `"hanging"`, `"middle"`, `"alphabetic"`, `"ideographic"`, or `"bottom"` |
| `imageSmoothingEnabled` | `true` | Bilinear filtering of resized or transformed images |
| `canvas` | | The owning screen or OffscreenCanvas; read-only |

Reading a color property returns its CSS serialization (`"#rrggbb"`, or `"rgba(r, g, b, a)"` when translucent); reading a gradient returns the gradient object. Invalid values raise an error.

`ctx:save()` pushes the properties, transform, and clip onto a stack of at most eight states; `ctx:restore()` pops them and does nothing when the stack is empty.

## Coordinates and colors

Coordinates, sizes, radii, and widths are finite numbers. The origin is at the top left, x grows rightward, and y grows downward. Pixel `(i, j)` covers the square from `(i, j)` to `(i + 1, j + 1)`, so its center is `(i + 0.5, j + 0.5)`. Shapes are anti-aliased by exact area coverage, so integer-aligned rectangles stay crisp, while a 1 px line needs `.5` coordinates: `ctx:line(0, 10.5, 100, 10.5)` covers exactly row 10, but `y = 10` blurs over rows 9 and 10.

Colors are CSS strings or packed integers:

- `"#rgb"`, `"#rgba"`, `"#rrggbb"`, `"#rrggbbaa"`;
- `"rgb(r, g, b)"`, `"rgba(r, g, b, a)"`, and `"rgb(r g b / a)"`, with channels as `0..255` or percentages and alpha as `0..1` or a percentage;
- the basic names `black`, `silver`, `gray`, `white`, `maroon`, `red`, `purple`, `fuchsia`, `green`, `lime`, `olive`, `yellow`, `navy`, `blue`, `teal`, `aqua`, `orange`, and `transparent`;
- a packed `0xAARRGGBB` integer, which skips string parsing. The alpha byte is required: `0xFFFF0000` is opaque red, `0xFF0000` is transparent. With 32-bit Lua integers, packed values above `0x7FFFFFFF` appear negative but keep their color bits.

Alpha 0 draws nothing, alpha 255 is opaque, and intermediate alpha values blend over the current image.

## Transforms

- `ctx:translate(x, y)`, `ctx:scale(x[, y])` (`y` defaults to `x`), and `ctx:rotate(angle)` modify the current transform. Angles are in radians; positive angles turn clockwise on screen, and multiples of a quarter turn are exact.
- `ctx:transform(a, b, c, d, e, f)` multiplies the transform by a matrix; `ctx:setTransform(a, b, c, d, e, f)` replaces it, and `ctx:resetTransform()` restores the identity.
- `ctx:getTransform() -> a, b, c, d, e, f` returns the current matrix.
- `ctx:toUser(x, y) -> x, y` maps a canvas pixel position, such as a touch point, back to user coordinates.

Negative scale factors mirror; a zero scale is an error. The accumulated transform must scale by at least 1/1024 and at most 1024. Positions, sizes, radii, stroke widths, gradients, clip rectangles, images, and text sizes all follow the transform.

While the transform is a translation plus a positive uniform scale, text is rasterized at the scaled size, so the font size times the scale must stay within the font's size range, and bitmap (DFN1) fonts cannot be drawn unless the scale is 1. Under a rotating, mirroring, or non-uniform transform, shapes and vector-font text are filled as outlines within 0.2 pixels and stroke widths follow the transform, while images are resampled through the transform. `fillShadow()` and bitmap fonts raise errors there, as do `clearRect()` and `clip()` unless the rectangle stays axis-aligned, as it does under quarter turns. Meshes are transformed only through their `viewport`, whose corner and size map through a translation and positive scale on each axis; any other transform raises an error when a `viewport` is given. Vertex positions stay in clip space.

To lay out a scene for a fixed design size on any panel, scale it to fit and center it:

```lua
local design_w, design_h = 320, 240
local s = math.min(screen.width / design_w, screen.height / design_h)
ctx:translate((screen.width - design_w * s) / 2, (screen.height - design_h * s) / 2)
ctx:scale(s)
```

## Rectangles and shapes

```lua
ctx:fillRect(x, y, w, h)
ctx:strokeRect(x, y, w, h)
ctx:clearRect(x, y, w, h)
```

`fillRect` fills with `fillStyle`; `strokeRect` strokes with `strokeStyle`, `lineWidth`, and `lineJoin`, centered on the rectangle's edges. Negative widths and heights extend left or up. `clearRect` replaces the pixels with transparent black without blending: transparent on an ARGB OffscreenCanvas, black on the screen. It needs a transform that keeps the rectangle axis-aligned: scales, flips, and quarter turns.

The context also has shortcut methods that draw common shapes directly. They are faster than building the same shape as a path, so use them for shapes drawn every frame:

```lua
ctx:fillCircle(x, y, radius)
ctx:strokeCircle(x, y, radius)
ctx:fillRoundRect(x, y, w, h, radius)
ctx:strokeRoundRect(x, y, w, h, radius)
ctx:strokeArc(x, y, radius, startAngle, endAngle[, counterclockwise])
ctx:line(x0, y0, x1, y1)
ctx:fillTriangle(x1, y1, x2, y2, x3, y3)
ctx:fillPolygon({ x1, y1, x2, y2, x3, y3, ... })
ctx:fillShadow(x, y, w, h, radius, blur)
```

Fills use `fillStyle`; strokes, `line`, and `strokeArc` use `strokeStyle`, `lineWidth`, and `lineCap`. Strokes are centered on the outline. Arc angles are in radians and increase clockwise; a sweep of a full turn or more draws a full ring, and equal angles draw nothing. Round-rectangle radii are clamped to `0..min(w, h) / 2`; non-positive radii of circles and arcs draw nothing.

`fillPolygon` takes a flat list of at least three points and fills it with the nonzero winding rule, so self-intersecting outlines such as a five-point star fill solid. Each pixel is blended once; draw adjacent translucent pieces as one polygon or path to avoid seams.

`fillShadow` draws the Gaussian-blurred shadow of a rounded rectangle in `fillStyle`, like CSS `box-shadow`. `blur` is the blur distance in user units (twice the standard deviation) and the shadow extends about `1.5 * blur` beyond the box; a blur under 0.5 pixels after scaling draws a plain rounded rectangle. Offset the box to cast the shadow, then draw the card on top. Shadows are computed exactly, so their cost grows with the covered area; bake repeated shadows into an OffscreenCanvas. RGB565 targets dither the falloff to avoid banding.

## Paths

```lua
ctx:beginPath()
ctx:moveTo(10, 80)
ctx:bezierCurveTo(40, 20, 80, 140, 110, 80)
ctx.strokeStyle = "#60e0a0"
ctx.lineWidth = 4
ctx:stroke()

local badge = display.Path2D()
badge:moveTo(20, 20)
badge:lineTo(60, 20)
badge:arc(60, 40, 20, -math.pi / 2, math.pi / 2)
badge:lineTo(20, 60)
badge:closePath()
ctx.fillStyle = "#4060ff"
ctx:fill(badge)
```

The context holds a current path, cleared by `ctx:beginPath()`; `display.Path2D() -> path` creates a reusable one. Both offer the same path methods:

- `moveTo(x, y)` starts a new subpath.
- `lineTo(x, y)`, `quadraticCurveTo(cpx, cpy, x, y)`, and `bezierCurveTo(cp1x, cp1y, cp2x, cp2y, x, y)` extend it. A curve without a current point starts at its first control point.
- `arc(x, y, radius, startAngle, endAngle[, counterclockwise])` adds an arc in radians, joined to the open subpath by a straight segment.
- `rect(x, y, w, h)` and `roundRect(x, y, w, h, radius)` add closed subpaths; `roundRect` takes one radius, as a number or a one-element list.
- `closePath()` closes the current subpath.

`ctx:fill([path])` fills with the nonzero rule, closing open subpaths implicitly; `ctx:stroke([path])` strokes with `lineWidth`, `lineCap`, and `lineJoin`, blending each pixel once even where the outline overlaps itself. Without an argument they draw the current path. Curves are flattened to within 0.2 user units when added, so drawing a path at a larger scale enlarges that error by the same factor. Path memory counts against the job's Lua memory budget.

`ctx:clip([path])` intersects the clip with a path that holds a single `rect()`, rounded to whole pixels; an empty path clips everything away. Other paths raise an error.

## Gradients

```lua
local sky = ctx:createLinearGradient(0, 0, 0, screen.height)
sky:addColorStop(0, "#1c2448")
sky:addColorStop(1, "#461a52")
local glow = ctx:createRadialGradient(80, 60, 0, 80, 60, 40)
glow:addColorStop(0, "#ffe08c")
glow:addColorStop(0.6, "#ff6e46")
glow:addColorStop(1, "rgba(120, 32, 80, 0)")
ctx.fillStyle = sky
ctx:fillRect(0, 0, screen.width, screen.height)
ctx.fillStyle = glow
ctx:fillCircle(80, 60, 40)
```

`ctx:createLinearGradient(x0, y0, x1, y1)` varies along the segment from `(x0, y0)` to `(x1, y1)`. `ctx:createRadialGradient(x0, y0, r0, x1, y1, r1)` supports circles that share a center with `r0 = 0`, varying from the center out to `r1`. `gradient:addColorStop(offset, color)` adds up to eight stops with offsets in `0..1`. A gradient without stops or with a zero-length segment or radius paints nothing; areas beyond the ends use the end colors. Gradient coordinates use the transform current at draw time. RGB565 targets dither gradients to avoid banding. Create gradients once and reuse them; a gradient used with `globalAlpha` below 1 builds a faded copy of its color table when the alpha changes.

## Text and fonts

```lua
ctx.font = "18px sans-serif"
ctx.fillStyle = "#ffffff"
ctx.textAlign = "center"
ctx.textBaseline = "middle"
ctx:fillText("Temperature", screen.width / 2, 40)

local noto <close> = assert(display.loadFont("Noto Sans SC", "/system/fonts/NotoSansSC-Regular-sub.ttf"))
ctx.font = "16px 'Noto Sans SC', sans-serif"
ctx.textAlign = "left"
ctx.textBaseline = "top"
local box = { maxWidth = 200, wrap = true, maxLines = 3, ellipsis = true }
local w, h = ctx:measureTextBox(long_text, box)
ctx:fillTextBox(long_text, 12, 80, box)
```

`ctx.font` takes a pixel size and a comma-separated family list, such as `"16px Noto, sans-serif"`; style and weight words before the size are accepted and ignored. Families are looked up among the fonts registered with `display.loadFont`, ignoring case; a generic family such as `sans-serif`, or a list with no registered family, selects the built-in font. Reading `ctx.font` returns the size and the selected family. Sizes are clamped to 8–64 pixels for the built-in font and 8–160 for vector fonts; bitmap fonts ignore the size.

- `ctx:fillText(text, x, y)` draws one line of valid UTF-8 text in `fillStyle`, which must be a color. `textAlign` places `x` at the left edge (`"start"`, `"left"`), center, or right edge (`"end"`, `"right"`). `textBaseline` places `y` at the top of the line (`"top"`, `"hanging"`), its middle, the baseline (`"alphabetic"`), or its bottom (`"bottom"`, `"ideographic"`).
- `ctx:measureText(text) -> metrics` returns `width`, `fontBoundingBoxAscent`, and `fontBoundingBoxDescent`; the line height is their sum.
- `ctx:fillTextBox(text, x, y[, options])` lays out a block of lines; `ctx:measureTextBox(text[, options]) -> width, height` measures it without drawing. `textAlign` aligns every line to `x`, and `textBaseline` places `y` at the top (`"top"`, `"hanging"`, `"alphabetic"`), middle, or bottom of the whole block.

| Box option | Default | Meaning |
| --- | --- | --- |
| `maxWidth` | none | Lines longer than this are cut, or wrapped with `wrap` |
| `wrap` | `false` | Break lines at spaces to fit `maxWidth`; a word wider than `maxWidth` breaks between characters |
| `maxLines` | none | Stop after this many lines |
| `ellipsis` | `false` | End a cut line with `...` |
| `lineHeight` | font height | Distance between line tops |

`\n` starts a new line in a box, and `\t` advances by four glyph widths. Positions are rounded to whole pixels. An empty string measures zero.

`display.loadFont(family, path) -> face | nil, err` loads a vector font or a DFN1 bitmap font, detected from the file contents, and registers it under `family` (1 to 31 characters without commas or quotes); loading another font under the same family replaces it. Failure codes are `not_found`, `invalid_font`, and `no_memory`. `face:close()` is idempotent; drawing or measuring with a closed font raises an error. A context keeps the face selected by its `font` alive.

- A vector font (`.ttf`, `.otf`, or the first face of a `.ttc`, at most 16 MiB) shares the global reference-counted font cache while in use and is freed after its last holder closes. Fonts are rendered anti-aliased with pair kerning. Rendered glyphs are cached per font, so repeated text is cheap. Codepoints the font does not map draw its missing-glyph shape. Outlines are parsed without bounds checks, so load only trusted font files, such as the system image's `/system/fonts/NotoSansSC-Regular-sub.ttf`.
- A DFN1 bitmap font preserves each glyph's advance, bounding box, baseline offset, and Unicode encoding. It is rendered at its stored size as a 1-bit bitmap. A missing glyph uses the font's configured fallback glyph if available; otherwise drawing and measurement raise an error.
- The built-in font supports printable ASCII, scaled with anti-aliasing; its ascent is a fixed fraction of the size.

The built-in `bdf_font_converter` skill converts horizontal Unicode BDF 2.1/2.2 files from writable storage into DFN1 on the device. The format limits the line height, glyph width, glyph height, and horizontal advance to 64 pixels, with at most 4096 glyphs and a 1 MiB file size.

## Images and raw pixels

```lua
local image = require("image")
local frame <close> = image.load_file(image_path)
local red_tile = string.rep("\0\248", 64 * 64)
screen:beginFrame({ clear = "#101820" })
ctx:drawImage(frame, 0, 0, 120, 90)
ctx:save()
ctx:translate(ship_x, ship_y)
ctx:rotate(angle)
ctx:drawImage(ship, -32, -20)
ctx:restore()
ctx:blit(130, 0, red_tile, { width = 64, height = 64, format = "rgb565" })
screen:endFrame()
```

`ctx:drawImage(source, dx, dy)`, `ctx:drawImage(source, dx, dy, dw, dh)`, and `ctx:drawImage(source, sx, sy, sw, sh, dx, dy, dw, dh)` draw an `image.frame` from the `image` module or an OffscreenCanvas at its natural size, scaled to a box, or from a source rectangle. Source rectangles are whole pixels inside the image; negative sizes extend left or up, and a zero size draws nothing. The source is drawn synchronously and not retained, and `globalAlpha` sets its opacity. A canvas cannot draw itself.

`drawImage` blends straight-alpha `RGBA` frames directly over the canvas. It premultiplies colors before filtering, so transparent pixels do not tint the edges. For opaque frames it uses an RGB565 or BGR888 view matching the target.

Resized and transformed images are filtered bilinearly while `imageSmoothingEnabled` is `true`, and sample the nearest source pixel, for pixel art, when it is `false`. With an axis-aligned transform the destination edges are rounded to whole pixels, and images drawn at their natural size are copied unfiltered either way. Unscaled opaque copies are the fastest path; with smoothing off, nearest scaling is next, and opaque same-format sources may be scaled by the display's 2D engine (the PPA on ESP32-P4). Set `imageSmoothingEnabled = false` for per-frame camera previews and upscaled low-resolution frames when speed matters more than smoothness. Bilinear filtering of large areas is the slowest path, and `globalAlpha` below 1 makes every path several times slower.

To fit an image inside a box without distortion, compute the box:

```lua
local info = frame:info()
local s = math.min(box_w / info.width, box_h / info.height)
local w, h = info.width * s, info.height * s
ctx:drawImage(frame, box_x + (box_w - w) / 2, box_y + (box_h - h) / 2, w, h)
```

`ctx:blit(x, y, bytes, options)` draws a Lua string of raw pixels. `options` must specify positive integer `width` and `height`, plus `format`: `"rgb565"` (little-endian pixels), `"rgb888"` (RGB byte order), or `"bgr888"` (BGR byte order). The string length must equal `width * height * bytes_per_pixel` exactly. `blit()` draws at natural size and otherwise follows the same state as `drawImage(image, x, y)`: transform, clip, `globalAlpha` and `imageSmoothingEnabled`. To scale or crop the pixels, draw them into an OffscreenCanvas first.

Images and raw pixels obey the current transform and clip.

## OffscreenCanvas

```lua
local card <close> = display.OffscreenCanvas(200, 120)
local card_ctx = card:getContext("2d")
card_ctx.fillStyle = "rgba(0, 0, 0, 0.44)"
card_ctx:fillShadow(10, 16, 180, 96, 12, 16)
card_ctx.fillStyle = "#1e2a44"
card_ctx:fillRoundRect(10, 10, 180, 96, 12)

screen:beginFrame()
ctx:drawImage(card, 40, 40)
screen:endFrame()
```

`display.OffscreenCanvas(width, height[, { format = "argb8888" }]) -> canvas` creates an offscreen image of 1 to 4096 pixels per side, initially transparent black. `format` is `"argb8888"` (default; premultiplied alpha, so sprites and cached layers keep transparent edges), `"rgb565"`, or `"rgb888"`. Pixels are allocated from the job's Lua memory budget: a 320 x 240 ARGB canvas takes 300 KiB and a 1024 x 600 RGB565 canvas 1.2 MiB.

Its context supports every drawing method of the screen's context without frames; its transform, clip, and save stack persist between calls. `canvas.width` and `canvas.height` give its size, `canvas:info()` returns `width`, `height`, and `format`, and `canvas:close()` releases the pixels and is idempotent; garbage collection and `<close>` also release them.

Use offscreen canvases to render static content once and reuse it every frame: backgrounds, panels with shadows, text labels, tile atlases, and sprites. A cached background in the screen's `format` copies fastest; restore only the changed region with `ctx:drawImage(background, x, y, w, h, x, y, w, h)`. For heavy scenes on large screens, render at a lower resolution into an OffscreenCanvas, upscale it with `ctx:drawImage(frame, 0, 0, screen.width, screen.height)`, and start each frame with `beginFrame({ discard = true })` since the upscale covers the whole screen.

`picture:set_pixels(canvas[, rect])` in `lvgl` copies an OffscreenCanvas into an LVGL image widget. Offscreen canvases are not `image.frame` objects, so functions in the `image` module do not accept them.

## 3D meshes

```lua
local cube = display.Mesh({
    positions = { -1, -1, 1,  1, -1, 1,  1, 1, 1,  -1, 1, 1 },
    uvs = { 0, 1,  1, 1,  1, 0,  0, 0 },
    indices = { 1, 2, 3,  1, 3, 4 },
})
local depth = display.DepthBuffer(screen.width, screen.height)
local camera = display.Mat4():perspective(math.rad(55), screen.width / screen.height, 0.1, 50)
camera:multiply(camera, display.Mat4():lookAt(0, 2, 6,  0, 0, 0,  0, 1, 0))
local model = display.Mat4()

screen:beginFrame({ clear = "#203048" })
depth:clear()
model:identity():rotate(angle, 0, 1, 0)
ctx:drawMesh(cube, { model = model, viewProjection = camera, depth = depth, texture = crate,
    light = { direction = { 0.4, 0.8, 0.3 } }, fog = { color = "#203048", near = 6, far = 20 } })
screen:endFrame()
```

`display.Mat4() -> matrix` creates an identity 4x4 matrix for column vectors. Methods modify the matrix and return it, so calls chain: `identity()`, `multiply(a, b)` (stores `a * b`; either may be the matrix itself), `translate(x, y, z)`, `rotate(angle, ax, ay, az)` (radians, counter-clockwise about an axis), `scale(sx, sy[, sz])`, `perspective(fovy, aspect, near, far)` (vertical field of view in radians), and `lookAt(eyeX, eyeY, eyeZ, targetX, targetY, targetZ, upX, upY, upZ)`. `perspective` and `lookAt` replace the matrix; `translate`, `rotate`, and `scale` multiply on the right, so the last call applies to vertices first. `matrix:transform(x, y, z) -> x, y, z, w` transforms a point. Clip space follows OpenGL, with y pointing up on screen.

`display.Mesh(spec) -> mesh` copies vertex data once into a reusable mesh. `positions` is a flat list of `x, y, z` triples (up to 65535 vertices). Optional `normals` (unit `x, y, z` per vertex, for smooth lighting; omit them for flat-shaded faces), `uvs` (`u, v` per vertex; `0..1` spans the texture once and repeats), and `colors` (one color per vertex, alpha ignored) must match the vertex count. `indices` lists 1-based vertex numbers, three per triangle, counter-clockwise when facing the camera; without `indices`, consecutive vertex triples form triangles.

`display.DepthBuffer(width, height) -> depth` allocates a 16-bit depth buffer of 1 to 4096 pixels per side from the job's Lua memory, released by garbage collection; its size must equal the target's size. Call `depth:clear()` before each frame.

`ctx:drawMesh(mesh, options) -> triangles` transforms, clips, lights, and rasterizes the mesh and returns the number of triangles drawn. Triangles are opaque and not anti-aliased; shared edges cover each pixel exactly once.

| Option | Default | Meaning |
| --- | --- | --- |
| `viewProjection` | required | World-to-clip matrix |
| `model` | identity | Object-to-world matrix; normals use it too, so scale uniformly |
| `depth` | none | Depth buffer for hidden-surface removal; without it, triangles draw in index order |
| `texture` | none | OffscreenCanvas sampled at the `uvs` with nearest filtering; ARGB texels with alpha below 128 are discarded |
| `color` | white | Base color multiplying vertex colors and texels |
| `cull` | `"back"` | `"back"`, `"none"`, or `"front"` faces to skip |
| `light` | unlit | `{ direction = { x, y, z }, color = white, ambient = "#404040" }`; `direction` points toward the light in world space |
| `fog` | none | `{ color, near, far }`; blends toward `color` between view distances `near` and `far` |
| `viewport` | whole target | `{ x, y, width, height }` area the clip space maps to |

Cost is dominated by filled pixels. On large screens, render the 3D scene into a half-resolution OffscreenCanvas and upscale it.

## Input events

```lua
local FRAME_MS = 33
local screen <close> = assert(display.open())
local ctx = screen:getContext("2d")
while true do
    local started = time.millis()
    local dt = screen:beginFrame({ clear = "#000000" })
    for event in screen:events() do
        if event.type == "tap" then select_at(event.x, event.y)
        elseif event.type == "swipe" then scroll(event.direction) end
    end
    update(dt)
    draw(ctx)
    screen:endFrame()
    time.sleep_ms(math.max(0, FRAME_MS - (time.millis() - started)))
end
```

Touch input arrives as events in screen coordinates; map them through a transform with `ctx:toUser(x, y)`. `screen:events()` returns an iterator that drains the queued events without waiting, for frame loops. `screen:poll([timeout_ms]) -> event | nil` returns the next event, waiting up to `timeout_ms` (default `0`), for scenes that redraw only on input.

| `type` | Fields | Meaning |
| --- | --- | --- |
| `"down"`, `"move"`, `"up"` | `id`, `x`, `y` | A touch point went down, moved, or lifted; track a finger by `id` |
| `"tap"` | `x`, `y` | A single finger lifted near where it went down, within 400 ms |
| `"swipe"` | `x`, `y`, `dx`, `dy`, `direction` | A single finger travelled quickly; `x, y` is the start, `direction` is `"left"`, `"right"`, `"up"`, or `"down"` |

`tap` and `swipe` follow the `up` event of the same touch. The queue holds 32 events; consecutive moves of the same point are merged, and the oldest event is dropped when it overflows, so drain it every frame. Screens without touch receive no events.

## Performance

Drive motion from the `dtMs` returned by `beginFrame()`, and cap the frame rate by sleeping for the rest of each frame as above; `beginFrame()` itself does not wait. Load images and fonts once; create gradients, paths, meshes, matrices, and pixel strings once and reuse them; and submit each frame with one `beginFrame()` / `endFrame()` pair. Property assignments and draw calls cost a few microseconds each, far less than the pixels they fill, so frame time is dominated by the area drawn. Prefer the shortcut shapes over paths for shapes drawn every frame, use `translate()` to move a prepared path or polygon instead of rebuilding it, and cache static layers in offscreen canvases. `examples/display_game_2d.lua` and `examples/display_game_3d.lua` are complete examples of a parallax sprite game and a lit, textured, fogged 3D scene.

## Differences from HTML Canvas

The context follows HTML Canvas where it can; these differences keep the binding small and fast on a microcontroller:

- The screen draws only between `beginFrame()` and `endFrame()`, and each `beginFrame()` resets the transform, clip, `save()` stack, and current path. There is no implicit presentation.
- Shortcut methods (`fillCircle`, `strokeCircle`, `fillRoundRect`, `strokeRoundRect`, `strokeArc`, `line`, `fillTriangle`, `fillPolygon`, `fillShadow`, `drawMesh`, `blit`, `fillTextBox`, `measureTextBox`, `toUser`) are extensions.
- Invalid property values, unknown names, and unsupported arguments raise errors instead of being ignored.
- The current path applies the transform when it is drawn, not as points are added; changing the transform between `moveTo` and `fill` draws the whole path with the new transform.
- Only the nonzero fill rule is supported, `clip()` accepts only a single rectangle, `roundRect` takes a single radius, and radial gradients must be concentric with `r0 = 0`.
- Gradient stops are interpolated with premultiplied alpha, so fading to a transparent stop does not darken.
- `fillText` has no `maxWidth`; text needs a color `fillStyle`. `font` accepts only a pixel size and family list, and `measureText` returns only the width and font bounding box. `textBaseline` positions use the font's line box.
- `drawImage` source rectangles are whole pixels, and axis-aligned destinations snap to whole pixels.
- `getTransform()` returns six numbers instead of a `DOMMatrix`, and the save stack holds eight states.
- Not provided: `strokeText`, `isPointInPath`, `ImageData` and `getImageData`/`putImageData`, line dashes, `shadowBlur` and shadow properties, `globalCompositeOperation`, filters, patterns, conic gradients, `arcTo`, `ellipse`, and HSL or extended color names.
