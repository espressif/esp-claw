local display = require("display")
local path = "/tmp/display-font-contract.dfn"
local header = string.pack("<c4i2i2i2I2I4I4", "DFN1", 7, 0, 6, 0, 1, 65)
local record = string.pack("<I4I4i2i2i2I2I2", 65, 0, 6, 0, 0, 5, 7)
local bitmap = string.char(0x70, 0x88, 0x88, 0xF8, 0x88, 0x88, 0x88)
local function write(data)
    local file <close> = assert(io.open(path, "wb"))
    assert(file:write(data))
end
local function rejected(fn)
    assert(not pcall(fn), "expected font argument or data rejection")
end

write(header .. record .. bitmap)
local screen <close> = assert(display.open())
local ctx = screen:getContext("2d")
local font <close> = assert(display.loadFont("contract", path))
ctx.font = "7px contract"
local w, h = ctx:measureTextBox("A")
assert(w == 6 and h == 7)
local fw, fh = ctx:measureTextBox("?")
assert(fw == w and fh == h)
rejected(function() display.loadFont("bad,family", path) end)
screen:beginFrame({ clear = "#101D22" })
ctx.fillStyle = "#7CE6AC"
ctx.textBaseline = "top"
ctx:fillText("A?", 10, 10)
screen:endFrame()
font:close()
font:close()
rejected(function() ctx:measureText("A") end)
for _ = 1, 16 do
    local temporary <close> = assert(display.loadFont("temporary", path))
    ctx.font = "7px temporary"
    assert(ctx:measureText("A").width == 6)
end
-- Truncation must be reported without leaving a live font handle.
write(header .. record)
local truncated, err = display.loadFont("truncated", path)
assert(truncated == nil and err.code == "invalid_font")
os.remove(path)
print("DISPLAY_FONT_CONTRACT_OK")
