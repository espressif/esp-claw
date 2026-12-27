idf_component_register(
    SRCS "mosaico_camera_service.c"
    INCLUDE_DIRS "include"
    # mosaico_module_camera is a conditional manifest dependency; the component manager adds it.
    PRIV_REQUIRES freertos log mosaico_module_mgr
)
