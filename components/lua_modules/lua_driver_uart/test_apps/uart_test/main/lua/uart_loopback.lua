local uart = require("uart")
local port, pin, baud = assert(args.port), assert(args.pin), assert(args.baud)
local timeout = args.timeout_ms

assert(not pcall(uart.new, port, -1, pin, baud), "TX -1 must be rejected")
assert(not pcall(uart.new, port, nil, nil, baud), "both nil pins must fail")
assert(not pcall(uart.new, port, pin, pin, baud, { parity = "bogus" }), "unknown parity must fail")
assert(not pcall(uart.new, port, pin, pin, baud, { bogus = 1 }), "unknown opt key must fail")
assert(not pcall(uart.new, args.invalid_port, pin, pin, baud), "out-of-range port must fail")
assert(not pcall(uart.new, port, args.unregistered_pin, pin, baud), "unregistered GPIO must fail")

-- TX and RX share one GPIO, so every byte written is received back.
local u = uart.new(port, pin, pin, baud)
assert(u:info().port == port)
assert(not pcall(uart.new, port, pin, pin, baud), "a port has a single owner")
u:flush_input()
assert(u:read(4, 0) == "", "non-blocking read of an empty buffer returns nothing")
assert(u:write("hello\n") == 6)
assert(u:read_line(64, timeout) == "hello\n", "text echo")
assert(u:write({ 0x00, 0x7f, 0xff }) == 3)
assert(u:read(3, timeout) == "\0\127\255", "binary echo")
u:write("abc")
require("time").sleep_ms(timeout)
assert(u:available() == 3, "available counts buffered bytes")
u:flush_input()
assert(u:available() == 0, "flush_input drops buffered bytes")
u:close()
u:close()

-- A closed port reopens with a different frame format and P2 helpers.
do
    local u2 <close> = uart.new(port, pin, pin, args.slow_baud, {
        data_bits = 7, parity = "even", stop_bits = 2, tx_buf_size = 256,
    })
    assert(u2:info().baud == args.slow_baud)
    u2:write("AT\r\n")
    assert(u2:wait_tx_done(timeout))
    assert(u2:read_line(16, timeout) == "AT\r\n", "7E2 echo")

    u2:flush_input()
    u2:set_baudrate(baud)
    u2:write("frame:OKENDtail")
    assert(u2:read_until("END", 64, timeout) == "frame:OKEND")
    assert(u2:read(4, timeout) == "tail")
    u2:flush_input()
end
return true
