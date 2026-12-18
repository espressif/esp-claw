local modules = require("mosaico_modules")

local slots, err = modules.list()
assert(slots, err and err.message)
assert(#slots == 2)
assert(slots[1].slot == "left")
assert(slots[2].slot == "right")

for _, slot in ipairs(slots) do
    assert(slot.presence == "unknown" or slot.presence == "absent" or slot.presence == "present")
    assert(slot.descriptor_state == "unknown" or slot.descriptor_state == "valid" or slot.descriptor_state == "invalid")
    assert(slot.owner == "free" or slot.owner == "claimed" or slot.owner == "restoring")
    assert(slot.board_variant == "v1.0" or slot.board_variant == "v1.2")
    assert(slot.i2c_port == 0 or slot.i2c_port == 1)
    assert(slot.i2c_sda == 0 and slot.i2c_scl == 1)
    assert(type(slot.pins) == "table")
    if slot.slot == "left" then
        assert(slot.address_select_gpio == 14)
        assert(slot.rotated_180 == false)
        assert(slot.pins.h2 == 53 and slot.pins.h4 == 48 and slot.pins.h13 == 33 and slot.pins.h15 == 34)
    else
        assert(slot.address_select_gpio == 39)
        assert(slot.rotated_180 == true)
        assert(slot.pins.h2 == 46 and slot.pins.h4 == 47 and slot.pins.h13 == 59 and slot.pins.h15 == 58)
    end
end

assert(modules.map_gpio("left", 53) == 53)
assert(modules.map_gpio("right", 53) == 46)
assert(modules.map_gpio("right", 33) == 59)
assert(modules.map_gpio("right", 34) == 58)

assert(not pcall(modules.claim, {}))
assert(not pcall(modules.claim, { type = "nonexistent_board_type" }))
assert(not pcall(modules.claim, { type = "relay", probe_while_claimed = true }))
assert(not pcall(modules.claim, { allow_invalid_descriptor = true }))
assert(not pcall(modules.claim, "right", { slot = "right", type = "relay" }))
assert(not pcall(modules.claim, "right", { allow_invalid_descriptor = true, board_id = 0 }))
assert(not pcall(modules.claim, { type = "relay", board_id = 65536 }))
assert(not pcall(modules.claim, { type = "relay", timeout_ms = 60001 }))

if slots[1].presence == "absent" and slots[2].presence == "absent" then
    local lease, claim_err = modules.claim({ type = "relay", timeout_ms = 0 })
    assert(not lease and claim_err and claim_err.code == "not_found")
end

return slots
