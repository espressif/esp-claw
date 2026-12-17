-- UART AT command exchange demo.
-- Args (optional): port=1, tx=14, rx=13, baud=115200.
local uart = require("uart")
local time = require("time")

local a = type(args) == "table" and args or {}
local function int_arg(k, default)
    return type(a[k]) == "number" and math.floor(a[k]) or default
end

local PORT = int_arg("port", 1)
local TX_GPIO = int_arg("tx", 14)
local RX_GPIO = int_arg("rx", 13)
local BAUD_RATE = int_arg("baud", 115200)

local u = nil

local function cleanup()
    if u then
        pcall(u.close, u)
        u = nil
    end
end

local function main()
    print(string.format(
        "[uart_at] open UART%d tx=%d rx=%d baud=%d",
        PORT, TX_GPIO, RX_GPIO, BAUD_RATE))

    u = uart.new(PORT, TX_GPIO, RX_GPIO, BAUD_RATE)
    u:flush_input()

    local request = "AT\r\n"
    u:write(request)
    print("[uart_at] sent request: " .. request:gsub("[\r\n]+", "\\r\\n"))

    time.sleep_ms(50)

    local reply = u:read_line(128, 500)
    if #reply > 0 then
        local trimmed = reply:gsub("[\r\n]+$", "")
        print("[uart_at] received line: " .. trimmed)
    else
        print("[uart_at] no line received within 500 ms")
    end

    print("[uart_at] polling RX buffer for 2 seconds...")
    for _ = 1, 100 do
        local available = u:available()
        if available > 0 then
            local read_len = available > 64 and 64 or available
            local chunk = u:read(read_len, 0)
            if #chunk > 0 then
                print(string.format("[uart_at] rx chunk (%d bytes): %q", #chunk, chunk))
            end
        end
        time.sleep_ms(20)
    end

    print("[uart_at] done")
end

local ok, err = xpcall(main, tostring)
cleanup()
if not ok then
    error(err)
end
