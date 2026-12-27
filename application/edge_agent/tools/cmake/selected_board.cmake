# Resolve the board directory selected by the generated Board Manager files.
set(EDGE_AGENT_BOARD_PATH "")
set(_board_generated "${CMAKE_SOURCE_DIR}/components/gen_bmgr_codes/CMakeLists.txt")
if(EXISTS "${_board_generated}")
    file(STRINGS "${_board_generated}" _board_path_line REGEX "^message\\(STATUS \"Board Path: .+\"\\)$")
    if(_board_path_line)
        list(GET _board_path_line 0 _board_path_line)
        string(REGEX REPLACE "^message\\(STATUS \"Board Path: (.*)\"\\)$" "\\1"
            EDGE_AGENT_BOARD_PATH "${_board_path_line}")
    endif()
endif()
