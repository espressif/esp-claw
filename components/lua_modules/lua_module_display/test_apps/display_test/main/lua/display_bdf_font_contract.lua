local display = require("display")
local storage = require("storage")

local root = storage.get_root_dir()
local bdf_path = storage.join_path(root, "display_font_contract.bdf")
local dfn_path = storage.join_path(root, "display_font_contract.dfn")
local action = type(args) == "table" and args.action or "prepare"

local bdf = [[STARTFONT 2.1
FONT contract
SIZE 9 75 75
FONTBOUNDINGBOX 8 9 0 -2
STARTPROPERTIES 3
FONT_ASCENT 7
FONT_DESCENT 2
DEFAULT_CHAR 63
ENDPROPERTIES
CHARS 5
STARTCHAR W
ENCODING 87
SWIDTH 500 0
DWIDTH 8 0
BBX 8 7 0 0
BITMAP
81
81
81
99
99
A5
42
ENDCHAR
STARTCHAR space
ENCODING 32
SWIDTH 250 0
DWIDTH 4 0
BBX 0 0 0 0
BITMAP
ENDCHAR
STARTCHAR g
ENCODING 103
SWIDTH 375 0
DWIDTH 6 0
BBX 5 7 0 -2
BITMAP
70
88
88
78
08
88
70
ENDCHAR
STARTCHAR question
ENCODING 63
SWIDTH 375 0
DWIDTH 6 0
BBX 5 7 0 0
BITMAP
70
88
08
10
20
00
20
ENDCHAR
STARTCHAR i
ENCODING 105
SWIDTH 188 0
DWIDTH 3 0
BBX 1 7 1 0
BITMAP
80
00
80
80
80
80
80
ENDCHAR
ENDFONT
]]

if action == "prepare" then
  local file <close> = assert(io.open(bdf_path, "wb"))
  assert(file:write(bdf) and file:close())
  os.remove(dfn_path)
  print("display BDF fixture prepared: " .. bdf_path)
  return
end

if action ~= "verify" then error("action must be prepare or verify") end
local font <close> = assert(display.loadFont("Contract", dfn_path))
local screen <close> = assert(display.open())
local ctx = screen:getContext("2d")
ctx.font = "9px contract"
assert(ctx.font == "9px Contract", "font reads back with the registered family: " .. ctx.font)
local metrics = ctx:measureText("Wi")
assert(metrics.fontBoundingBoxAscent == 7 and metrics.fontBoundingBoxDescent == 2,
  string.format("ascent/descent mismatch: %d/%d", metrics.fontBoundingBoxAscent, metrics.fontBoundingBoxDescent))
local function size(text)
  local width, height = ctx:measureTextBox(text)
  assert(ctx:measureText(text).width == width)
  return width, height
end
local width, height = size("Wi")
assert(width == 11 and height == 9, string.format("Wi metrics mismatch: %dx%d", width, height))
width, height = size("g?")
assert(width == 12 and height == 9, string.format("g? metrics mismatch: %dx%d", width, height))
width, height = size("\t")
assert(width == 16 and height == 9, string.format("tab metrics mismatch: %dx%d", width, height))
width, height = size("Ω")
assert(width == 6 and height == 9, string.format("fallback metrics mismatch: %dx%d", width, height))

screen:beginFrame({ clear = "#102030" })
ctx.fillStyle = "#ffffff"
ctx.textBaseline = "top"
ctx:fillText("Wi g? Ω", 16, 16)
screen:endFrame()
font:close()
screen:beginFrame()
local ok, err = pcall(ctx.fillText, ctx, "W", 0, 0)
assert(not ok and tostring(err):find("closed", 1, true), "the context must not draw with a closed font")
screen:endFrame()
print("display DFN contract passed: proportional=11x9 descender=12x9 tab=16x9 fallback=6x9")
