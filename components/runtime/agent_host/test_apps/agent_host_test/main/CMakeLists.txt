idf_component_register(
    SRCS "agent_host_test.c" "test_admission.c" "test_console.c" "test_streams.c"
    PRIV_REQUIRES agent_host claw_agent_double claw_test_runner cjson console esp_timer freertos unity
    WHOLE_ARCHIVE
)

# The console mailbox is a private agent_host unit; its bounds are tested directly.
idf_component_get_property(agent_host_dir agent_host COMPONENT_DIR)
target_include_directories(${COMPONENT_LIB} PRIVATE "${agent_host_dir}/src")
