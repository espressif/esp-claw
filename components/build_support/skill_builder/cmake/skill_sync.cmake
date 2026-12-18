include_guard(GLOBAL)

function(skill_builder_add_source_root source_root)
    if(NOT IS_ABSOLUTE "${source_root}")
        message(FATAL_ERROR "Generated skill source root must be absolute")
    endif()
    if(TARGET skill_builder_sync_skills)
        message(FATAL_ERROR "Register generated skill sources before configuring skill synchronization")
    endif()
    set_property(GLOBAL APPEND PROPERTY CLAW_SKILL_GENERATED_SOURCE_ROOTS "${source_root}")
endfunction()

function(skill_builder_require_args function_name prefix)
    foreach(required_arg IN LISTS ARGN)
        if(NOT ${prefix}_${required_arg})
            message(FATAL_ERROR "${function_name} requires ${required_arg}")
        endif()
    endforeach()
endfunction()

function(skill_builder_add_target target_name)
    if(NOT target_name)
        message(FATAL_ERROR "skill_builder_add_target requires a target name")
    endif()
    if(NOT TARGET "${target_name}")
        message(FATAL_ERROR "skill_builder_add_target requires an existing target: ${target_name}")
    endif()
    set_property(GLOBAL APPEND PROPERTY CLAW_SKILL_BUILD_DEPENDENCY_TARGETS "${target_name}")
    if(TARGET skill_builder_sync_skills)
        add_dependencies(skill_builder_sync_skills "${target_name}")
    endif()
endfunction()

function(skill_builder_get_dependency_targets out_var)
    get_property(property_set GLOBAL PROPERTY CLAW_SKILL_BUILD_DEPENDENCY_TARGETS SET)
    if(NOT property_set)
        set(${out_var} "" PARENT_SCOPE)
        return()
    endif()

    get_property(dependency_targets GLOBAL PROPERTY CLAW_SKILL_BUILD_DEPENDENCY_TARGETS)
    list(REMOVE_DUPLICATES dependency_targets)
    set(${out_var} "${dependency_targets}" PARENT_SCOPE)
endfunction()

function(skill_builder_configure_skill_sync)
    set(one_value_args TARGET SKILL_OUTPUT_DIR)
    cmake_parse_arguments(arg "" "${one_value_args}" "" ${ARGN})

    skill_builder_require_args(skill_builder_configure_skill_sync arg TARGET SKILL_OUTPUT_DIR)

    idf_build_get_property(python PYTHON)
    set(script_args
        --build-dir "${CMAKE_BINARY_DIR}"
        --skill-output-dir "${arg_SKILL_OUTPUT_DIR}"
    )
    get_property(generated_roots GLOBAL PROPERTY CLAW_SKILL_GENERATED_SOURCE_ROOTS)
    list(REMOVE_DUPLICATES generated_roots)
    foreach(source_root IN LISTS generated_roots)
        list(APPEND script_args --generated-source-root "${source_root}")
    endforeach()

    add_custom_target(skill_builder_sync_skills ALL
        COMMAND ${python} "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tools/sync_component_skills.py" ${script_args}
        DEPENDS
                "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tools/sync_component_skills.py"
                "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tools/skill_sync_common.py"
                "${CMAKE_BINARY_DIR}/project_description.json"
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        VERBATIM
    )

    skill_builder_get_dependency_targets(dependency_targets)
    if(dependency_targets)
        add_dependencies(skill_builder_sync_skills ${dependency_targets})
    endif()

    add_dependencies(${arg_TARGET} skill_builder_sync_skills)
endfunction()
