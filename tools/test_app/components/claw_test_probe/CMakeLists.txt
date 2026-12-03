idf_component_register(
    SRCS "claw_test_probe.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_driver_pcnt freertos unity
)
