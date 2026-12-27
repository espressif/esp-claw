# Sets PROJECT_VER, the only firmware version, from the nearest v<X.Y.Z> tag without the "v".
# Include after ESP-IDF's project.cmake and before project(). -DPROJECT_VER=X.Y.Z overrides the tag;
# sources without a reachable tag use the first line of version.txt in the project directory, then a placeholder.
set(CLAW_FIRMWARE_VERSION_FALLBACK "0.0.0-unknown")
# esp_app_desc_t.version is a 32-byte field including the terminator.
set(CLAW_FIRMWARE_VERSION_MAX_LEN 31)
set(CLAW_FIRMWARE_VERSION_FILE "${CMAKE_SOURCE_DIR}/version.txt")

if(NOT DEFINED PROJECT_VER)
    # git_describe re-runs CMake when HEAD moves; failures and untagged history never match the tag pattern.
    git_describe(claw_firmware_git_version "${CMAKE_SOURCE_DIR}" "--match=v[0-9]*" "--abbrev=8")
    if(claw_firmware_git_version MATCHES "^v[0-9]+\\.[0-9]+\\.[0-9]+")
        string(REGEX REPLACE "^v" "" PROJECT_VER "${claw_firmware_git_version}")
    elseif(EXISTS "${CLAW_FIRMWARE_VERSION_FILE}")
        file(STRINGS "${CLAW_FIRMWARE_VERSION_FILE}" PROJECT_VER LIMIT_COUNT 1)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CLAW_FIRMWARE_VERSION_FILE}")
        message(WARNING "No v<X.Y.Z> git tag is reachable; using version.txt: ${PROJECT_VER}")
    else()
        set(PROJECT_VER "${CLAW_FIRMWARE_VERSION_FALLBACK}")
        message(WARNING "No v<X.Y.Z> git tag or version.txt found; using ${PROJECT_VER}. "
            "Fetch tags or pass -DPROJECT_VER=X.Y.Z")
    endif()
endif()

string(LENGTH "${PROJECT_VER}" claw_firmware_version_length)
if(NOT PROJECT_VER MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+([-+][0-9A-Za-z.+-]+)?$"
    OR claw_firmware_version_length GREATER CLAW_FIRMWARE_VERSION_MAX_LEN)
    message(FATAL_ERROR "PROJECT_VER \"${PROJECT_VER}\" must be X.Y.Z with an optional -/+ suffix, "
        "at most ${CLAW_FIRMWARE_VERSION_MAX_LEN} characters")
endif()
message(STATUS "Firmware version: ${PROJECT_VER}")
