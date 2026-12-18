idf_component_register(
    SRCS
        "src/canvas2d.c"
        "src/canvas2d_blend.c"
        "src/canvas2d_gradient.c"
        "src/canvas2d_image.c"
        "src/canvas2d_mesh.c"
        "src/canvas2d_outline.c"
        "src/canvas2d_path.c"
        "src/canvas2d_raster.c"
        "src/canvas2d_shadow.c"
        "src/canvas2d_shapes.c"
        "src/canvas2d_text.c"
        "src/canvas2d_ttf.c"
    INCLUDE_DIRS
        "include"
    PRIV_INCLUDE_DIRS
        "src"
        "third_party/stb"
    PRIV_REQUIRES
        esp_painter
)

# Raster inner loops dominate frame time; the default -Os costs about 2x here.
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)
# Font parsing, text layout, path and outline building run once per glyph, path or shape, so they stay small.
set_source_files_properties(src/canvas2d_ttf.c src/canvas2d_text.c src/canvas2d_path.c src/canvas2d_outline.c
                            PROPERTIES COMPILE_OPTIONS "-Os")
