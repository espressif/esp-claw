-- Compute safe layout bounds and visible row spans for the active board display
-- using board_manager and the display_shape library.
--
-- Optional args (table):
--   width         (number) screen width in pixels (default: 240)
--   height        (number) screen height in pixels (default: 240)
--   header_height (number) top header height in pixels (default: 36)
--   footer_height (number) bottom footer height in pixels (default: 36)
--   min_bar_width (number) required horizontal width for header/footer rows (default: 140)

local board_manager = require("board_manager")
local display_shape = require("display_shape")

local opts = type(args) == "table" and args or {}
local width = opts.width or 240
local height = opts.height or 240
local header_h = opts.header_height or 36
local footer_h = opts.footer_height or 36
local min_bar_w = opts.min_bar_width or 140

local display = board_manager.get_display_shape()
local frame = display_shape.new(width, height, {
    shape = display.shape,
    corner_radius = display.corner_radius,
})

local sx, sy, sw, sh = frame:safe_rect()
local header_y = frame:top_for(min_bar_w, header_h) or sy
local footer_y = frame:bottom_for(min_bar_w, footer_h) or (sy + sh - footer_h)
local center_x, center_w = frame:span(math.floor(height / 2) - 10, 20)

return {
    shape = frame.shape,
    radius = frame.radius,
    safe_rect = { x = sx, y = sy, w = sw, h = sh },
    header_y = header_y,
    footer_y = footer_y,
    center_span = { x = center_x, w = center_w },
}
