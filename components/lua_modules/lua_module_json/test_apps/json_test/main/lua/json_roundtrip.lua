local json = require("json")

local value = json.decode('{"missing":null,"array":[],"object":{},"items":[1,null,3],"id":"9007199254740993"}')
assert(value.missing == json.null)
assert(value.items[2] == json.null and #value.items == 3)
assert(json.encode(value.array) == "[]")
assert(json.encode(value.object) == "{}")
assert(json.encode(json.array({})) == "[]")
assert(json.encode(json.object({})) == "{}")
assert(json.decode(json.encode(value)).id == "9007199254740993")
assert(json.decode("16777217") == 16777217) -- Must use lua_Integer even with 32-bit Lua.
assert(json.decode("2147483647") == 2147483647)
assert(json.decode("9007199254740993") == "9007199254740993")
assert(json.decode("-18446744073709551615") == "-18446744073709551615")
local stamp = math.maxinteger >= 1794477196000 and 1794477196000 or "1794477196000"
assert(json.decode('{"lastModified":1794477196000}').lastModified == stamp)
assert(json.decode("false") == false)
assert(json.decode("null") == json.null)
assert(json.decode('"\\\\u0000"') == "\\u0000")
assert(json.encode("a\0b") == '"a\\u0000b"')

local function rejects(fn, value)
    local ok = pcall(fn, value)
    assert(not ok, "expected rejection")
end
assert(json.decode('"a\\u0000b"') == "a\0b")
rejects(json.decode, '{"a":1,"a":2}')
rejects(json.decode, '{"a":1} garbage')
rejects(json.decode, string.rep("[", 1000) .. "0" .. string.rep("]", 1000))
rejects(json.decode, '"\255"')
rejects(json.encode, "\255")
rejects(json.encode, {[1] = "a", [3] = "c"})
rejects(json.encode, {[1] = "a", name = "mixed"})
rejects(json.encode, json.array({name = "wrong"}))
rejects(json.encode, 0/0)
rejects(json.encode, math.huge)
local cycle = {}
cycle.self = cycle
rejects(json.encode, cycle)

local large = string.rep("搜索结果", 4096)
assert(json.decode(json.encode({text = large})).text == large)

assert(json.decode('{"a\\u0000b":1}')["a\0b"] == 1)
assert(json.decode('"\\ud83d\\ude00"') == "😀")
for _, bad in ipairs({"01", "1.", "1e", "[1,]", "{,}", '"\\ud800"', '"\\udc00"'}) do
    rejects(json.decode, bad)
end
return true
