cmake_minimum_required(VERSION 3.21)

set(source_revision "unknown")
if(GIT_EXECUTABLE)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${SOURCE_DIR}" rev-parse --verify HEAD
        OUTPUT_VARIABLE head OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE result ERROR_QUIET)
    string(LENGTH "${head}" head_length)
    if(result EQUAL 0 AND head_length EQUAL 40 AND head MATCHES "^[a-f0-9]+$")
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" --no-optional-locks -C "${SOURCE_DIR}"
                status --porcelain --untracked-files=no --ignore-submodules=none
            OUTPUT_VARIABLE changes OUTPUT_STRIP_TRAILING_WHITESPACE
            RESULT_VARIABLE result ERROR_QUIET)
        if(result EQUAL 0)
            set(source_revision "${head}")
            if(NOT changes STREQUAL "")
                string(APPEND source_revision "+dirty")
            endif()
        endif()
    endif()
endif()

file(CONFIGURE OUTPUT "${REVISION_HEADER}" CONTENT
    "#define PORTHOLE_WIN_BUILD_REVISION \"SourceRevision=@source_revision@\\0\"\n"
    @ONLY)
