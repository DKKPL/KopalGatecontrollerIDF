# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.22)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# Firmware version from the last git tag vMAJOR.MINOR.PATCH, written to the VERSION file in the
# project folder. Modbus registers 102/103 and CLI command 8 (version) show MAJOR.MINOR.
set(GIT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")

find_package(Git QUIET)
if(GIT_FOUND)
    # Retrieve the version from the tag, e.g. v0.9.0-3-g047a785
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" describe --tags --long --match "v[0-9]*"
        WORKING_DIRECTORY ${GIT_ROOT}
        OUTPUT_VARIABLE GIT_VERSION
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_VARIABLE stderr
        ERROR_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE return_code
    )
    if(return_code)
        message(STATUS "git describe failed: ${stderr}")
    endif()

    # Configure again after a commit, checkout or new tag, so VERSION stays current.
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse --git-path logs/HEAD --git-path refs/tags --git-path packed-refs
        WORKING_DIRECTORY ${GIT_ROOT}
        OUTPUT_VARIABLE git_files
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    string(REPLACE "\n" ";" git_files "${git_files}")
    foreach(git_file IN LISTS git_files)
        get_filename_component(git_file "${git_file}" ABSOLUTE BASE_DIR "${GIT_ROOT}")
        if(EXISTS "${git_file}")
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${git_file}")
        endif()
    endforeach()
endif()

# Without a version tag the build stops: a wrong version (e.g. 0.0) would make a Modbus
# client think the board runs old firmware with the old register numbering.
if(NOT GIT_VERSION MATCHES "^v(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)-([0-9]+)-g([0-9a-f]+)$")
    message(FATAL_ERROR "No firmware version: git describe gave \"${GIT_VERSION}\". Tag a commit "
                        "as vMAJOR.MINOR.PATCH (e.g. git tag v0.9.0) or fetch the tags (git fetch --tags).")
endif()
set(VERSION_MAJOR ${CMAKE_MATCH_1})
set(VERSION_MINOR ${CMAKE_MATCH_2})
set(VERSION_PATCH ${CMAKE_MATCH_3})
set(VERSION_COMMIT ${CMAKE_MATCH_4})
set(VERSION_HASH ${CMAKE_MATCH_5})

# Write VERSION, one field per line; it is only rewritten when the version changes.
file(CONFIGURE OUTPUT "${GIT_ROOT}/VERSION" @ONLY CONTENT [=[
MAJOR=@VERSION_MAJOR@
MINOR=@VERSION_MINOR@
PATCH=@VERSION_PATCH@
COMMIT=@VERSION_COMMIT@
HASH=@VERSION_HASH@
]=])

# MAJOR and MINOR reach the code as APP_VERSION_MAJOR and APP_VERSION_MINOR. The commit count
# and hash stay out: they change with every commit and would rebuild every file each time.
idf_build_set_property(COMPILE_DEFINITIONS "APP_VERSION_MAJOR=${VERSION_MAJOR}" APPEND)
idf_build_set_property(COMPILE_DEFINITIONS "APP_VERSION_MINOR=${VERSION_MINOR}" APPEND)
message(STATUS "Firmware version (VERSION): ${VERSION_MAJOR}.${VERSION_MINOR}.${VERSION_PATCH}-${VERSION_COMMIT}-${VERSION_HASH}")

project(KopalGatecontrollerIDF)
