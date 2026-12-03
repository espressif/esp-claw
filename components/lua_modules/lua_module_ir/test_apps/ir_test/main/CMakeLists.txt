idf_component_register(
    SRCS "test_ir.c"
    EMBED_TXTFILES "lua/ir_capture_vectors.lua" "lua/ir_codec.lua" "lua/ir_json_protocols.lua" "lua/ir_protocol_register.lua"
                   "lua/ir_remote_lib.lua" "../../../lib/ir_remote.lua" "../../../fs_image/ir/protocols.jsonl"
    PRIV_REQUIRES claw_test_lua claw_test_runner lua_module_ir lua_module_time unity
    WHOLE_ARCHIVE
)
