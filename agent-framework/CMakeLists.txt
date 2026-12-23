# Rust std threads and locks cannot run under the FreeRTOS linux port, so linux builds export only the C ABI.
# Test apps link test_support/claw_agent_double instead of the runtime.
if(IDF_TARGET STREQUAL "linux")
    idf_component_register(INCLUDE_DIRS "crates/claw-cabi/include")
    return()
endif()

idf_component_register(
    SRCS
        "crates/claw-sys/csrc/claw_rs_atomic.c"
        "crates/claw-sys/csrc/claw_rs_idf_compat.c"
        "crates/claw-sys/csrc/claw_rs_http_init.c"
        "crates/claw-sys/csrc/claw_rs_http_poll.c"
        "crates/claw-sys/csrc/claw_rs_log.c"
    INCLUDE_DIRS
        "crates/claw-cabi/include"
    REQUIRES
        claw_lua_runtime
        esp_http_client
        esp_timer
        esp-tls
        mbedtls
        freertos
        pthread
    WHOLE_ARCHIVE
)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/ClawRustTarget.cmake")
claw_resolve_rust_target(claw_rust_target "${IDF_TARGET}")
set(claw_rust_profile "release")
set(CLAW_RUST_PREBUILT_DIR
    "${CMAKE_CURRENT_SOURCE_DIR}/crates/claw-cabi/prebuilt" CACHE PATH
    "Root containing per-IDF-target prebuilt libclaw_cabi.a.zst archives")

if(CLAW_RUST_PREBUILT_DIR)
    get_filename_component(claw_rust_prebuilt_dir
        "${CLAW_RUST_PREBUILT_DIR}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
    set(claw_rust_prebuilt_archive
        "${claw_rust_prebuilt_dir}/${IDF_TARGET}/libclaw_cabi.a.zst")
    if(NOT EXISTS "${claw_rust_prebuilt_archive}")
        message(FATAL_ERROR
            "Prebuilt Rust archive not found: ${claw_rust_prebuilt_archive}. "
            "Run agent-framework/build-idf-staticlib.sh first.")
    endif()

    find_program(CLAW_ZSTD_EXECUTABLE NAMES zstd)
    if(NOT CLAW_ZSTD_EXECUTABLE)
        message(FATAL_ERROR
            "zstd is required to unpack ${claw_rust_prebuilt_archive}")
    endif()

    set(claw_rust_unpack_dir
        "${CMAKE_CURRENT_BINARY_DIR}/claw-rust-prebuilt/${IDF_TARGET}")
    set(claw_rust_lib "${claw_rust_unpack_dir}/libclaw_cabi.a")
    add_custom_command(
        OUTPUT "${claw_rust_lib}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${claw_rust_unpack_dir}"
        COMMAND "${CLAW_ZSTD_EXECUTABLE}" -d -f -q
                "${claw_rust_prebuilt_archive}" -o "${claw_rust_lib}"
        DEPENDS "${claw_rust_prebuilt_archive}"
        COMMENT "Unpacking prebuilt Claw Rust archive (${IDF_TARGET})"
        VERBATIM
    )
    add_custom_target(claw_rust_unpack DEPENDS "${claw_rust_lib}")
    message(STATUS
        "Using compressed prebuilt Claw Rust archive: ${claw_rust_prebuilt_archive}")
else()
    set(claw_rust_lib
        "${CMAKE_CURRENT_SOURCE_DIR}/target/${claw_rust_target}/${claw_rust_profile}/libclaw_cabi.a")

    set(claw_rust_flags "--cfg espidf_time64")
    if(IDF_TARGET STREQUAL "esp32s3")
        string(APPEND claw_rust_flags " -C target-feature=-s32c1i")
    endif()
    if("$ENV{CLAW_DEBUG}" STREQUAL "1")
        set(claw_rust_logging_feature "rich_logging")
        set(claw_rust_build_std_feature_args)
    else()
        set(claw_rust_logging_feature "prod_logging")
        set(claw_rust_build_std_feature_args -Z build-std-features=optimize_for_size)
        string(APPEND claw_rust_flags " -Zunstable-options -Cpanic=immediate-abort")
    endif()

    add_custom_target(claw_rust_build
        BYPRODUCTS "${claw_rust_lib}"
        COMMAND "${CMAKE_COMMAND}" -E env
                CARGO_PROFILE_RELEASE_LTO=fat
                "RUSTFLAGS=${claw_rust_flags}"
                cargo +esp rustc --release -p claw-cabi --lib --crate-type staticlib
                --no-default-features
                --features ${claw_rust_logging_feature}
                --target ${claw_rust_target}
                -Z build-std=std,panic_abort
                ${claw_rust_build_std_feature_args}
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        COMMENT "Building claw-cabi Rust staticlib (${claw_rust_target})"
        VERBATIM
        USES_TERMINAL
    )
endif()

add_library(claw_cabi_rust STATIC IMPORTED GLOBAL)
set_target_properties(claw_cabi_rust PROPERTIES
    IMPORTED_LOCATION "${claw_rust_lib}"
    INTERFACE_LINK_LIBRARIES "idf::esp_http_client;idf::esp_timer;idf::esp-tls;idf::mbedtls;idf::esp_libc;idf::freertos;idf::pthread"
)

target_link_libraries(${COMPONENT_LIB} PUBLIC claw_cabi_rust)
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=select")

if(CLAW_RUST_PREBUILT_DIR)
    add_dependencies(claw_cabi_rust claw_rust_unpack)
    add_dependencies(${COMPONENT_LIB} claw_rust_unpack)
else()
    add_dependencies(claw_cabi_rust claw_rust_build)
    add_dependencies(${COMPONENT_LIB} claw_rust_build)
endif()
