# Applies PATCH to the current directory (a FetchContent source tree) unless it is
# already applied, so re-running the patch step on an existing checkout is harmless.
# Usage: cmake -DPATCH=<file> -P ApplyPatch.cmake
find_package(Git REQUIRED)
execute_process(COMMAND "${GIT_EXECUTABLE}" apply --reverse --check "${PATCH}"
                RESULT_VARIABLE already OUTPUT_QUIET ERROR_QUIET)
if(already EQUAL 0)
    return()
endif()
execute_process(COMMAND "${GIT_EXECUTABLE}" apply "${PATCH}" RESULT_VARIABLE failed)
if(failed)
    message(FATAL_ERROR "Could not apply ${PATCH}")
endif()
