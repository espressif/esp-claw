idf_component_register(
    SRCS "test_canvas2d.c"
    PRIV_REQUIRES canvas2d claw_test_runner unity
    EMBED_FILES "test_font.ttf"
    WHOLE_ARCHIVE
)
