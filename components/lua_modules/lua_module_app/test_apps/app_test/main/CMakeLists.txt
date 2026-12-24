idf_component_register(
    SRCS "test_app_commands.c"
    PRIV_REQUIRES claw_lua_runtime claw_test_runner lua_module_app lua_module_runtime lua_module_storage lua_module_thread unity
    WHOLE_ARCHIVE
)

# The IPC fixture Apps are shared with the benchmark docs; embed them and stage copies at run time.
set(ipc_dir "${COMPONENT_DIR}/../../ipc")
# target_add_binary_data() names its generated source after the file name, so copy each fixture to a unique name first.
foreach(file foreground/launcher.json foreground/main.lua foreground/progress.lua background/launcher.json background/main.lua)
    string(MAKE_C_IDENTIFIER "ipc_${file}" symbol)
    configure_file("${ipc_dir}/${file}" "${CMAKE_CURRENT_BINARY_DIR}/ipc_fixtures/${symbol}" COPYONLY)
    target_add_binary_data(${COMPONENT_TARGET} "${CMAKE_CURRENT_BINARY_DIR}/ipc_fixtures/${symbol}" BINARY RENAME_TO ${symbol})
endforeach()
# The package template in examples/ must stay publishable.
target_add_binary_data(${COMPONENT_TARGET} "${COMPONENT_DIR}/../../../examples/app_project_example.lua" BINARY)
target_add_binary_data(${COMPONENT_TARGET} "${COMPONENT_DIR}/../../../lib/app_data.lua" BINARY)
target_add_binary_data(${COMPONENT_TARGET} "${COMPONENT_DIR}/lua/data_contract.lua" BINARY)
