---
{
  "name": "theme_creator",
  "description": "查看、切换设备桌面主题，按描述用 AI 设计并安装龙虾桌面背景，或直接把本地图片设为主题。AI 绘图需配置图像生成模型。"
}
---

# 桌面主题

用 `system.theme` 查询和切换主题。制作主题还需 `runtime`、`storage`、`image`、`json`，仅 AI 绘图使用 `image_gen`。以下是 `lua_exec` 参数。

## 查询与切换

查询或切换前先查清单与当前 ID，按名称列出并标明当前项：

```json
{"code":"local t=require('system').theme; if not t then return nil,{code='unsupported',message='设备不支持 Lua 主题管理'} end; local list,e=t.list(); if not list then return nil,e end; local id,err=t.current(); if not id then return nil,err end; return {themes=list,current=id}"}
```

按 `id` 或 `name` 匹配，重名或意图不清时请用户选择。找不到时列出可选项，不自行绘图。将 `classic` 替换为匹配的 ID；返回 `true` 才表示已应用并保存。

```json
{"code":"return require('system').theme.apply(args.id)","args":{"id":"classic"}}
```

## 制作并安装

先查已有主题。如果只有 `clock`，说明当前仅支持时钟桌面，不调用绘图或安装脚本。场景桌面要求屏幕短边至少 240 像素，AI 绘图仅生成方形背景（不生成角色或透明切图），如需自定义头饰或应用页顶饰，可通过本地透明图片参数可选附加。首页、网络卡片与应用网格共用背景。拟定简短的 `name`（最多 63 个 UTF-8 字节）和未占用的 `id`（`[a-z0-9][a-z0-9_-]{0,30}`，不可用 `classic` 或 `clock`）。默认安装后立即应用；用户只要安装时传 `"apply":false`。

将用户描述整理成一段 `prompt`：保留指定场景、画风和配色；方形满幅，中央为龙虾或二维码留出简洁空间，底部留出状态和网络信息区域，避免文字、图标、水印和边框。横竖屏会裁去部分边缘。`palette` 下各项均为选填 `#RRGGBB`：`background`（壁纸底色，以及网络信息与应用名称的半透明衬底，默认 `#102434`）、`text`（主文字，默认 `#FFFFFF`）、`muted`（次要文字，默认 `#CDE5F0`）、`surface`（无图标占位卡片与长按操作菜单底色）、`border`（无图标占位卡片与长按操作菜单边框色）。请选用与壁纸和衬底对比明显的颜色；默认文字为浅色，浅色壁纸须显式设置深色 `text` 和 `muted`。

仅在用 `prompt` 绘图时，调用 `lua_exec` 前先向用户提示正在绘制的主题名和预计耗时（1～2 分钟），每次创作只提示一次。随后在同一轮直接调用脚本，不等待用户回复。查询、切换或使用本地图片时不提示。

```json
{"path":"{CUR_SKILL_DIR}/scripts/create.lua","timeout_ms":180000,"args":{"id":"moon_bay","name":"月光海湾","prompt":"深蓝色月夜海湾，银色月光映在海面，清爽像素画，方形满幅。中央和底部是平静暗色海面，两侧点缀礁石，无角色、文字、图标、水印或边框。","palette":{"background":"#071A32","text":"#FFFFFF","muted":"#ABD9FF"}}}
```

用户要直接用已有图片时，只传 `source_path`，不传 `prompt`。使用用户指定的设备可读绝对路径或 DATA 相对路径，支持后缀与内容一致的 `.jpg`、`.jpeg`、`.png`，不上传、不修改原图。

```json
{"path":"{CUR_SKILL_DIR}/scripts/create.lua","timeout_ms":30000,"args":{"id":"my_bay","name":"我的海湾","source_path":"photos/bay.jpg"}}
```

仅在用户实际提供了对应本地带透明通道的 PNG 文件时，才额外传入 `head_attachment_path`（比例接近 `72×40`，按目标尺寸写入 `head_attachment.png`，随头部运动）或 `launcher_header_path`（比例接近 `240×24`，按目标尺寸写入 `launcher_header.png`，显示在应用页顶部）；切勿编造路径，且不接受无透明通道的图片。可通过可选布尔参数 `show_antennae` 控制是否显示触角（省略时，配置 `head_attachment_path` 默认隐藏，否则默认显示；皇冠、蝴蝶结、护目镜等轻量头饰可显式传 `"show_antennae":true`，触角绘制在头饰下方）。

脚本请求 1024×1024 的 AI 图片，按实际 JPEG/PNG 类型解码。两种来源均居中裁方、双线性缩放到 240×240，透明部分与 `palette.background`（默认 `#102434`）合成。脚本在转为 RGB565 时启用抖色以减轻渐变色带，再保存为不透明的 `background.png`；若传入头饰或顶饰路径，则校验透明度并缩放到目标尺寸后保存为 8 位非交错 RGBA PNG，连同 `theme.json` 安装到 DATA 的 `themes/<id>/`。输入解码后最多 1920×1080 个像素，JPEG 最大 4 MiB，PNG 最大 8 MiB。

按 `installed` 和 `applied` 分别报告结果。遇错说明实际 `code` 和 `message`，不自动重试或覆盖。`not_configured` 时可建议配置图像生成模型或改用本地图片；`conflict` 时请用户选择已有主题或换 ID。若错误含 `installed:true`，主题包已完整保留，排除问题后仅需切换（如先退出独占屏幕的应用）。超时或取消后先查询状态，勿重复生成。
