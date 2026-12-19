-- Transmit a sequence of RMT pulses on tx_gpio and capture the result on rx_gpio.
--
-- Optional args (table):
--   tx_gpio    (number) GPIO used for RMT transmission (default: 39)
--   rx_gpio    (number) GPIO used for RMT reception (default: 38)
--   timeout_ms (number) receive wait timeout in milliseconds (default: 1000)

local rmt = require("rmt")

local opts = type(args) == "table" and args or {}
local tx_gpio = type(opts.tx_gpio) == "number" and math.floor(opts.tx_gpio) or 39
local rx_gpio = type(opts.rx_gpio) == "number" and math.floor(opts.rx_gpio) or 38
local timeout_ms = type(opts.timeout_ms) == "number" and math.floor(opts.timeout_ms) or 1000

local symbols = {
    { level0 = 1, duration0 = 1000, level1 = 0, duration1 = 1000 },
    { level0 = 1, duration0 = 500,  level1 = 0, duration1 = 1500 },
    { level0 = 1, duration0 = 1500, level1 = 0, duration1 = 500 },
}

local tx <close>, tx_err = rmt.tx({ gpio = tx_gpio })
if not tx then
    error("rmt.tx failed: " .. tostring(tx_err))
end

local rx <close>, rx_err = rmt.rx({ gpio = rx_gpio })
if not rx then
    error("rmt.rx failed: " .. tostring(rx_err))
end

local ok, arm_err = rx:start()
if not ok then
    error("rx:start failed: " .. tostring(arm_err))
end

local send_ok, send_err = tx:send(symbols)
if not send_ok then
    error("tx:send failed: " .. tostring(send_err))
end

local received, recv_err = rx:read(timeout_ms)
if not received then
    error("rx:read failed: " .. tostring(recv_err))
end

return {
    tx_gpio = tx_gpio,
    rx_gpio = rx_gpio,
    count = #received,
    symbols = received,
}
