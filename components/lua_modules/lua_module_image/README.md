# 图片处理

用 `local image = require("image")` 加载图片、处理摄像头或截图帧、转换颜色并保存 JPEG 或 PNG。

## API

只改变尺寸、选区或方向时，用 `resize`、`crop`、`rotate` 或 `flip`。只改变像素格式或合成底色时，用 `convert`。需要同时做多项处理时，用 `transform`，无需为每一步创建中间帧。

| 调用 | 作用 |
|---|---|
| `image.load_file(path)` | 按文件后缀读取 JPEG 或 PNG，返回 `image.frame`，保留透明度。 |
| `image.save_file(path, frame, opts?)` | 保存图片，返回 `{path, mime_type, width, height, bytes}` 或 `nil, {code, message}`。PNG 可传 `compression`，JPEG 可传 `background`。 |
| `image.resize(frame, opts)` | 将整帧缩放到 `width` × `height`，可用 `filter` 指定采样方式。 |
| `image.crop(frame, rect)` | 裁剪 `width` × `height` 的矩形，起点 `x`、`y` 默认为 0。 |
| `image.rotate(frame, angle)` | 顺时针旋转，角度必须为 90 的整数倍。 |
| `image.flip(frame, mode)` | 按 `"horizontal"`、`"vertical"` 或 `"both"` 镜像。 |
| `image.convert(frame, format, opts?)` | 转换格式，可传底色 `background` 和抖色开关 `dither`。 |
| `image.transform(frame, opts)` | 合并裁剪、缩放、旋转、镜像和格式转换。可指定 `format`、`background`、`dither`。 |
| `image.receive_frame()` | 从当前任务收件箱接收帧，失败返回 `nil, detail`。 |
| `frame:info()` | 返回 `{width, height, bytes, pixel_format, timestamp_us, valid}`。 |
| `frame:data()` | 将当前帧的字节复制到 Lua 字符串，大图开销高。 |
| `frame:release()` | 释放当前视图。优先用 `<close>` 自动释放。 |
| `frame:send(sender)` | 将唯一存活的帧视图转移给其他任务，成功后发送方不可再用。 |

`background` 是合成透明像素用的 `0xRRGGBB` 整数，不是字符串，也不用于填充画布。读取、变换或转换失败会抛出 Lua 错误。

## 像素格式

给 `format` 传下表左列的常量。`frame:info().pixel_format` 返回中间列的字符串。

| 常量 | 标识 | 含义 |
|---|---|---|
| `image.RGB565` | `RGBP` | 小端 RGB565，适合 16 位显示 |
| `image.RGB565_BE` | `RGBR` | 大端 RGB565 |
| `image.RGB888` | `RGB3` | 红、绿、蓝各一字节 |
| `image.BGR888` | `BGR3` | 蓝、绿、红各一字节 |
| `image.RGBA8888` | `RGBA` | 红、绿、蓝、透明度各一字节，颜色未预乘，透明度 0 为全透明、255 为不透明 |
| `image.GRAY8` | `GREY`、`Y800` | 单字节灰度 |
| `image.YUYV`、`image.UYVY` | `YUYV`、`UYVY` | 摄像头打包的 YUV 4:2:2 输入 |
| `image.JPEG`、`image.MJPEG` | `JPEG`、`MJPG` | 压缩帧，不是逐像素数据 |

## image.load_file

读取设备上有权限的 SYSTEM 或 DATA 文件，后缀 `.png`、`.jpg`、`.jpeg` 不区分大小写，须与内容一致。读取失败抛出 Lua 错误。

- JPEG 保留压缩数据，需要像素时才解码。
- PNG 有透明通道或透明色 `tRNS` 时输出 `RGBA`，无透明度的灰度图输出 `GREY`，其他输出 `RGB3`。支持调色板和隔行图片；16 位样本缩放为 8 位。
- 透明图片缩放后直接保存为 PNG 即可保留透明度。

```lua
local image = require("image")
local storage = require("storage")
local root = storage.get_root_dir()
local src <close> = image.load_file(storage.join_path(root, "icon.png"))
local small <close> = image.resize(src, {width = 72, height = 40})
assert(image.save_file(storage.join_path(root, "small.png"), small))
```

## image.resize、image.crop、image.rotate、image.flip

这四个操作均返回独立帧。像素输入保留原格式和透明度；JPEG、MJPEG、YUYV、UYVY 输入解码为 RGB888。

- `image.resize(src, {width = 128, height = 96})`：宽高必须是正整数。`filter` 默认 `"bilinear"`，按透明度加权，避免透明边缘渗色。像素画和二维码可用 `"nearest"`。
- `image.crop(src, {x = 8, y = 4, width = 64, height = 32})`：`x`、`y` 从左上角算起，默认均为 0。宽高必须是正整数，矩形不能超出源图。
- `image.rotate(src, -90)`：负数表示逆时针旋转，旋转 90 或 270 度会交换宽高。
- `image.flip(src, "horizontal")`：水平镜像；`"vertical"` 为垂直镜像，`"both"` 为同时镜像两个方向。

## image.convert

`image.convert(frame, format, opts?)` 不改变尺寸，读取当前视图的实际像素。重复转换原始帧可复用该帧的普通格式转换结果。指定背景合成或抖色时独立计算。释放原帧不会使仍存活的转换结果失效。

- `background`：`0xRRGGBB` 整数。将 `RGBA` 变成不透明像素时必须传入，黑色也要显式写 `0x000000`。不透明输入无需合成；保留 `RGBA` 时不要传底色。
- `dither`：布尔值，默认 `false`。仅 `RGB565` 和 `RGB565_BE` 输出可开启。用于减轻渐变色带，已量化的 565 输入不重复抖色。
- 需要 JPEG 文件时优先直接调用 `image.save_file()`。需要压缩帧时对不透明像素调用 `image.convert(frame, image.JPEG)`。不能把普通像素编码成视频流或任意打包的 YUV。

```lua
local image = require("image")
local storage = require("storage")
local path = storage.join_path(storage.get_root_dir(), "picture.png")
local src <close> = image.load_file(path)
local lcd <close> = image.convert(src, image.RGB565, {background = 0x102434, dither = true})
```

`ctx:drawImage(src, 0, 0)` 和 `picture:set_pixels(src)` 可直接使用透明帧，保留背景透出的效果。仅当需要固定底色的 16 位图时才使用上例中的 `lcd`。视觉算法则需按接口要求转换输入格式。

## image.transform

`image.transform(frame, opts)` 依次裁剪、缩放、顺时针旋转、镜像，再输出目标格式的独立帧。只填需要的选项。

| 选项 | 规则 |
|---|---|
| `crop` | 与 `image.crop` 的矩形相同，例如 `{x = 8, y = 4, width = 64, height = 32}`。省略时使用整帧。 |
| `width`、`height` | **旋转后的最终尺寸**，必须同时提供或同时省略；省略时不缩放。 |
| `filter` | 与 `image.resize` 相同，默认 `"bilinear"`。 |
| `rotate`、`flip_x`、`flip_y` | `rotate` 为 90 的整数倍，默认 0。两个布尔值分别控制旋转后的水平和垂直镜像，默认 `false`。 |
| `format` | 默认与几何操作相同。可指定 RGB、BGR、RGBA 或灰度格式，不能输出压缩帧或打包 YUV。 |
| `background`、`dither` | 与 `image.convert` 相同。要给透明图合成底色，须同时指定不透明的 `format`。要保留透明度，省略底色和格式。 |

例如，居中裁方并缩放为 240 × 240 的屏幕背景，合成底色后抖色到 RGB565：

```lua
local image = require("image")
local storage = require("storage")
local root = storage.get_root_dir()
local src <close> = image.load_file(storage.join_path(root, "picture.png"))
local info = src:info()
local side = math.min(info.width, info.height)
local output <close> = image.transform(src, {
    crop = {x = (info.width - side) // 2, y = (info.height - side) // 2, width = side, height = side},
    width = 240, height = 240,
    format = image.RGB565, background = 0x102434, dither = true,
})
assert(image.save_file(storage.join_path(root, "background.png"), output))
```

## image.save_file

后缀决定输出格式，路径必须位于可写 DATA 目录，父目录须已存在。保存会替换已有文件，失败时会清理未完成的输出，原文件可能丢失。需要保留原图时请使用新路径。

- PNG 按行无损压缩，保留 RGBA、灰度或 RGB 数据。`compression` 为 0～9 的整数，默认 3，0 表示不压缩。JPEG 输入会先解码。
- JPEG 或 MJPEG 压缩帧写入 JPEG 时保留原始编码。其他像素按质量 80 流式编码。保存 RGBA 为 JPEG 必须指定 `background`。
- PNG 不接受 `background`，JPEG 不接受 `compression`。两者都不接受 `dither`，传错选项会返回 `nil, detail`，其中 `detail.code` 为 `invalid_args`。
- 保存失败时检查 `detail.code`：`invalid_args`、`path_denied`、`invalid_state`、`no_memory`、`too_large`、`not_supported` 或 `write_failed`。参数类型错误、读取或变换失败会抛出 Lua 错误。任务取消或超时会终止调用。

```lua
local image = require("image")
local storage = require("storage")
local root = storage.get_root_dir()
local src <close> = image.load_file(storage.join_path(root, "picture.png"))
local saved, err = image.save_file(storage.join_path(root, "copy.jpg"), src, {background = 0xFFFFFF})
if not saved then return nil, err end
return saved
```

## frame:send 与 image.receive_frame

通过 `thread.ipc.open(job_id)` 获得发送端，先释放同一帧的其他共享视图。`frame:send(sender)` 成功返回 `true` 并转移所有权，不复制像素。失败返回 `nil, detail`，发送方仍可释放或重试。接收任务等待 `"inbox"` 后调用 `local frame <close> = assert(image.receive_frame())`。关闭收件箱会释放未领取的帧。

- 发送失败时，`detail.code` 为 `closed`、`shared`、`full` 或 `unavailable`。
- 接收失败时，`detail.code` 为 `empty`、`wrong_type` 或 `closed`。

## 资源限制

- JPEG 输入最大 4 MiB，PNG 输入最大 8 MiB，PNG 单边最多 4096 像素。输出文件最大 8 MiB。
- 每帧最多 1920 × 1080 个像素。灰度、RGB565、RGB888、RGBA8888 每像素分别占 1、2、3、4 字节。1024 × 1024 的透明图片仅像素就需 4 MiB。
- 帧和转换缓冲区受设备可用内存及系统保留空间限制。高分辨率图片请及时用 `<close>` 或 `frame:release()` 释放。摄像头帧的所有共享视图都释放后，采集缓冲区才能复用。
- 支持硬件加速的设备可自动加速部分转换和双线性缩放。不支持的格式、缩放比例、对齐方式以及透明度处理、抖色使用软件路径。缩放后只需 RGB565 时，用 `image.transform` 直接输出目标格式，避免保留中间帧。
