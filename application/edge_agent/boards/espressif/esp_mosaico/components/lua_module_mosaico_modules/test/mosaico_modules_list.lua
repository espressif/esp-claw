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
end

return slots
