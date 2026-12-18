set(BOARD_SKILL_SKILLS_DIR "${CMAKE_BINARY_DIR}/generated_skills/lua_module_board_manager/skills")
set(BOARD_SKILL_GENERATOR "${CMAKE_CURRENT_LIST_DIR}/../tools/generate_board_skill.py")
set(BOARD_SKILL_METADATA_YAML "${CMAKE_SOURCE_DIR}/components/gen_bmgr_codes/gen_board_metadata.yaml")
set(BOARD_SKILL_GENERATED_CMAKELISTS "${CMAKE_SOURCE_DIR}/components/gen_bmgr_codes/CMakeLists.txt")
set(BOARD_SKILL_OUTPUT_MD "${BOARD_SKILL_SKILLS_DIR}/board_hardware_info/SKILL.md")
set(BOARD_SKILL_OUTPUT_REFERENCE_MD "${BOARD_SKILL_SKILLS_DIR}/board_hardware_info/references/board.md")
set(BOARD_SKILL_GENERATOR_ARGS
    --metadata-yaml "${BOARD_SKILL_METADATA_YAML}"
    --output-md "${BOARD_SKILL_OUTPUT_MD}"
    --output-reference-md "${BOARD_SKILL_OUTPUT_REFERENCE_MD}"
)
set(BOARD_SKILL_GENERATOR_DEPENDS
    "${BOARD_SKILL_GENERATOR}"
    "${BOARD_SKILL_METADATA_YAML}"
    "${BOARD_SKILL_GENERATED_CMAKELISTS}"
)

if(EXISTS "${BOARD_SKILL_GENERATED_CMAKELISTS}")
    file(STRINGS "${BOARD_SKILL_GENERATED_CMAKELISTS}" BOARD_SKILL_BOARD_PATH_LINE REGEX "^message\\(STATUS \"Board Path: .+\"\\)$")
    if(BOARD_SKILL_BOARD_PATH_LINE)
        list(GET BOARD_SKILL_BOARD_PATH_LINE 0 BOARD_SKILL_BOARD_PATH_LINE)
        string(REGEX REPLACE "^message\\(STATUS \"Board Path: (.*)\"\\)$" "\\1" BOARD_SKILL_BOARD_PATH "${BOARD_SKILL_BOARD_PATH_LINE}")
        set(BOARD_SKILL_BOARD_README "${BOARD_SKILL_BOARD_PATH}/README.md")
        if(EXISTS "${BOARD_SKILL_BOARD_README}")
            list(APPEND BOARD_SKILL_GENERATOR_ARGS --board-readme "${BOARD_SKILL_BOARD_README}")
            list(APPEND BOARD_SKILL_GENERATOR_DEPENDS "${BOARD_SKILL_BOARD_README}")
        endif()
    endif()
endif()

idf_build_get_property(python PYTHON)

add_custom_command(
    OUTPUT "${BOARD_SKILL_OUTPUT_MD}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${BOARD_SKILL_SKILLS_DIR}/board_hardware_info"
    COMMAND ${python} "${BOARD_SKILL_GENERATOR}" ${BOARD_SKILL_GENERATOR_ARGS}
    DEPENDS ${BOARD_SKILL_GENERATOR_DEPENDS}
    COMMENT "CLAW Generating board hardware skill from gen_board_metadata.yaml"
    VERBATIM
)

add_custom_target(board_hardware_info_generate_skill DEPENDS "${BOARD_SKILL_OUTPUT_MD}")
add_dependencies(${COMPONENT_LIB} board_hardware_info_generate_skill)
skill_builder_add_target(board_hardware_info_generate_skill)

skill_builder_add_source_root("${CMAKE_BINARY_DIR}/generated_skills/lua_module_board_manager")
