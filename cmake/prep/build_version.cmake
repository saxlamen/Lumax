# Set build variables if env variables are defined
# These are used in configured files such as manifests for different packages
if(DEFINED ENV{BRANCH})
    set(GITHUB_BRANCH $ENV{BRANCH})
endif()
if(DEFINED ENV{BUILD_VERSION})  # cmake-lint: disable=W0106
    set(BUILD_VERSION $ENV{BUILD_VERSION})
endif()
if(DEFINED ENV{CLONE_URL})
    set(GITHUB_CLONE_URL $ENV{CLONE_URL})
endif()
if(DEFINED ENV{COMMIT})
    set(GITHUB_COMMIT $ENV{COMMIT})
endif()
if(DEFINED ENV{TAG})
    set(GITHUB_TAG $ENV{TAG})
endif()

# The Lumax release version names the bundles (Info.plist, cpack). It is read here so both
# build paths below can use it; the generated lumax_version.h at the bottom of this file uses
# the same value.
set(LUMAX_VERSION_FILE "${CMAKE_SOURCE_DIR}/LUMAX_VERSION")
# Reading the file below is not a configure dependency on its own, so bumping the version and
# rebuilding left the previous value in the bundles. Register it so the next build reconfigures.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${LUMAX_VERSION_FILE}")
if(EXISTS "${LUMAX_VERSION_FILE}")
    file(STRINGS "${LUMAX_VERSION_FILE}" LUMAX_VERSION_STR LIMIT_COUNT 1)
    string(STRIP "${LUMAX_VERSION_STR}" LUMAX_VERSION_STR)
else()
    set(LUMAX_VERSION_STR "1.0.0")
endif()

find_package(Git)

# Gather latest upstream release tag reachable from HEAD (the rebased base version).
#
# Lumax tags its own releases on top of the rebased history, so a Lumax tag is always
# newer than any upstream tag and would win a bare `--match "v*"`. That collapsed this
# variable onto the Lumax version and lost the rebase base it exists to record. Upstream
# versions open with a four digit year while Lumax releases use one or two digit majors,
# so excluding those majors leaves the upstream tags as the only candidates.
set(GIT_REBASE_TAG "")
if(GIT_EXECUTABLE)
    execute_process(
            COMMAND ${GIT_EXECUTABLE} describe --tags --abbrev=0 --match "v*"
                    --exclude "v[0-9].[0-9]*" --exclude "v[0-9][0-9].[0-9]*"
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            OUTPUT_VARIABLE GIT_REBASE_TAG
            RESULT_VARIABLE GIT_REBASE_TAG_ERROR_CODE
            OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    if(GIT_REBASE_TAG_ERROR_CODE)
        set(GIT_REBASE_TAG "")
    else()
        string(REGEX REPLACE "^v" "" GIT_REBASE_TAG "${GIT_REBASE_TAG}")
    endif()
endif()

# Check if env vars are defined before attempting to access them, variables will be defined even if blank
if((DEFINED ENV{BRANCH}) AND (NOT "$ENV{BUILD_VERSION}" STREQUAL ""))  # cmake-lint: disable=W0106
    # If BRANCH is defined and BUILD_VERSION is not empty, then we are building from CI.
    # BUILD_VERSION is the Lumax tag this release is cut from; it names the bundles, but
    # PROJECT_VERSION is the upstream rebase base the UI reports, so a tagged release must
    # not collapse the two onto the Lumax tag - doing so made "Rebased from Sunshine" print
    # the Lumax version. Fall back to the tag only when git cannot see an upstream tag,
    # which happens on a shallow checkout.
    MESSAGE("Got from CI '$ENV{BRANCH}' branch and version '$ENV{BUILD_VERSION}'")
    set(CMAKE_PROJECT_VERSION $ENV{BUILD_VERSION})
    string(REGEX REPLACE "^v" "" CMAKE_PROJECT_VERSION ${CMAKE_PROJECT_VERSION})  # remove the v prefix if it exists
    set(PROJECT_VERSION "${GIT_REBASE_TAG}")
    if(PROJECT_VERSION STREQUAL "")
        set(PROJECT_VERSION "${CMAKE_PROJECT_VERSION}")
    endif()
    set(SUNSHINE_REBASE_VERSION "${GIT_REBASE_TAG}" CACHE INTERNAL "Rebased upstream Sunshine version" FORCE)
    MESSAGE("Rebased Sunshine Tag Version: ${PROJECT_VERSION}")
else()
    # Generate Sunshine Version based of the git tag
    # https://github.com/nocnokneo/cmake-git-versioning-example/blob/master/LICENSE
    if(GIT_EXECUTABLE)
        MESSAGE("${CMAKE_SOURCE_DIR}")
        get_filename_component(SRC_DIR "${CMAKE_SOURCE_DIR}" DIRECTORY)
        #Get current Branch
        execute_process(
                COMMAND ${GIT_EXECUTABLE} rev-parse --abbrev-ref HEAD
                WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                OUTPUT_VARIABLE GIT_DESCRIBE_BRANCH
                RESULT_VARIABLE GIT_DESCRIBE_ERROR_CODE
                OUTPUT_STRIP_TRAILING_WHITESPACE
        )
        # Gather current commit
        execute_process(
                COMMAND ${GIT_EXECUTABLE} rev-parse --short HEAD
                WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                OUTPUT_VARIABLE GIT_DESCRIBE_VERSION
                RESULT_VARIABLE GIT_DESCRIBE_ERROR_CODE
                OUTPUT_STRIP_TRAILING_WHITESPACE
        )
        # Check if Dirty
        execute_process(
                COMMAND ${GIT_EXECUTABLE} diff --quiet --exit-code
                WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                RESULT_VARIABLE GIT_IS_DIRTY
                OUTPUT_STRIP_TRAILING_WHITESPACE
        )
        if(NOT GIT_REBASE_TAG_ERROR_CODE AND NOT GIT_REBASE_TAG STREQUAL "")
            string(REGEX REPLACE "^v" "" PROJECT_VERSION "${GIT_REBASE_TAG}")
            set(SUNSHINE_REBASE_VERSION "${GIT_REBASE_TAG}" CACHE INTERNAL "Rebased upstream Sunshine version" FORCE)
            MESSAGE("Rebased Sunshine Tag Version: ${PROJECT_VERSION}")
        endif()
        # The bundles are named after the Lumax release, not after the upstream base.
        set(CMAKE_PROJECT_VERSION "${LUMAX_VERSION_STR}")
        if(NOT GIT_DESCRIBE_ERROR_CODE)
            MESSAGE("Sunshine Branch: ${GIT_DESCRIBE_BRANCH}")
            set(GITHUB_COMMIT "${GIT_DESCRIBE_VERSION}")
            if(GIT_REBASE_TAG_ERROR_CODE OR GIT_REBASE_TAG STREQUAL "")
                if(NOT GIT_DESCRIBE_BRANCH STREQUAL "master")
                    set(PROJECT_VERSION ${PROJECT_VERSION}-${GIT_DESCRIBE_VERSION})
                    MESSAGE("Sunshine Version: ${GIT_DESCRIBE_VERSION}")
                endif()
                if(GIT_IS_DIRTY)
                    set(PROJECT_VERSION ${PROJECT_VERSION}-dirty)
                    MESSAGE("Git tree is dirty!")
                endif()
            endif()
        else()
            MESSAGE(ERROR ": Got git error while fetching tags: ${GIT_DESCRIBE_ERROR_CODE}")
        endif()
    else()
        MESSAGE(WARNING ": Git not found, cannot find git version")
    endif()
endif()

# set date variables
set(PROJECT_YEAR "1990")
set(PROJECT_MONTH "01")
set(PROJECT_DAY "01")

# Extract year, month, and day (do this AFTER version parsing)
# Note: Cmake doesn't support "{}" regex syntax
if(PROJECT_VERSION MATCHES "^([0-9][0-9][0-9][0-9])\\.([0-9][0-9][0-9][0-9]?)\\.([0-9]+)$")
    message("Extracting year and month/day from PROJECT_VERSION: ${PROJECT_VERSION}")
    # First capture group is the year
    set(PROJECT_YEAR "${CMAKE_MATCH_1}")

    # Second capture group contains month and day
    set(MONTH_DAY "${CMAKE_MATCH_2}")

    # Extract month (first 1-2 digits) and day (last 2 digits)
    string(LENGTH "${MONTH_DAY}" MONTH_DAY_LENGTH)
    if(MONTH_DAY_LENGTH EQUAL 3)
        # Format: MDD (e.g., 703 = month 7, day 03)
        string(SUBSTRING "${MONTH_DAY}" 0 1 PROJECT_MONTH)
        string(SUBSTRING "${MONTH_DAY}" 1 2 PROJECT_DAY)
    elseif(MONTH_DAY_LENGTH EQUAL 4)
        # Format: MMDD (e.g., 1203 = month 12, day 03)
        string(SUBSTRING "${MONTH_DAY}" 0 2 PROJECT_MONTH)
        string(SUBSTRING "${MONTH_DAY}" 2 2 PROJECT_DAY)
    endif()

    # Ensure month is two digits
    if(PROJECT_MONTH LESS 10 AND NOT PROJECT_MONTH MATCHES "^0")
        set(PROJECT_MONTH "0${PROJECT_MONTH}")
    endif()
    # Ensure day is two digits
    if(PROJECT_DAY LESS 10 AND NOT PROJECT_DAY MATCHES "^0")
        set(PROJECT_DAY "0${PROJECT_DAY}")
    endif()
endif()

# Parse PROJECT_VERSION to extract major, minor, and patch components
if(PROJECT_VERSION MATCHES "([0-9]+)\\.([0-9]+)\\.([0-9]+)")
    set(PROJECT_VERSION_MAJOR "${CMAKE_MATCH_1}")
    set(CMAKE_PROJECT_VERSION_MAJOR "${CMAKE_MATCH_1}")

    set(PROJECT_VERSION_MINOR "${CMAKE_MATCH_2}")
    set(CMAKE_PROJECT_VERSION_MINOR "${CMAKE_MATCH_2}")

    set(PROJECT_VERSION_PATCH "${CMAKE_MATCH_3}")
    set(CMAKE_PROJECT_VERSION_PATCH "${CMAKE_MATCH_3}")
endif()

# Split PROJECT_VERSION_PATCH for RC file (Windows VERSIONINFO requires values <= 65535)
# PROJECT_VERSION_PATCH can be 0-245959, so we split it into two parts:
# - Last 2 digits for RC_VERSION_REVISION
# - Leading digits for RC_VERSION_BUILD (0 if original is <= 99)
math(EXPR RC_VERSION_BUILD "${PROJECT_VERSION_PATCH} / 100")
math(EXPR RC_VERSION_REVISION "${PROJECT_VERSION_PATCH} % 100")

message("PROJECT_FQDN: ${PROJECT_FQDN}")
message("PROJECT_NAME: ${PROJECT_NAME}")
message("PROJECT_VERSION: ${PROJECT_VERSION}")
message("PROJECT_VERSION_MAJOR: ${PROJECT_VERSION_MAJOR}")
message("PROJECT_VERSION_MINOR: ${PROJECT_VERSION_MINOR}")
message("PROJECT_VERSION_PATCH: ${PROJECT_VERSION_PATCH}")
message("CMAKE_PROJECT_VERSION: ${CMAKE_PROJECT_VERSION}")
message("CMAKE_PROJECT_VERSION_MAJOR: ${CMAKE_PROJECT_VERSION_MAJOR}")
message("CMAKE_PROJECT_VERSION_MINOR: ${CMAKE_PROJECT_VERSION_MINOR}")
message("CMAKE_PROJECT_VERSION_PATCH: ${CMAKE_PROJECT_VERSION_PATCH}")
message("RC_VERSION_BUILD: ${RC_VERSION_BUILD}")
message("RC_VERSION_REVISION: ${RC_VERSION_REVISION}")
message("PROJECT_YEAR: ${PROJECT_YEAR}")
message("PROJECT_MONTH: ${PROJECT_MONTH}")
message("PROJECT_DAY: ${PROJECT_DAY}")

list(APPEND SUNSHINE_DEFINITIONS PROJECT_FQDN="${PROJECT_FQDN}")
list(APPEND SUNSHINE_DEFINITIONS PROJECT_NAME="${PROJECT_NAME}")
list(APPEND SUNSHINE_DEFINITIONS PROJECT_VERSION="${PROJECT_VERSION}")
list(APPEND SUNSHINE_DEFINITIONS PROJECT_VERSION_MAJOR="${PROJECT_VERSION_MAJOR}")
list(APPEND SUNSHINE_DEFINITIONS PROJECT_VERSION_MINOR="${PROJECT_VERSION_MINOR}")
list(APPEND SUNSHINE_DEFINITIONS PROJECT_VERSION_PATCH="${PROJECT_VERSION_PATCH}")
list(APPEND SUNSHINE_DEFINITIONS PROJECT_VERSION_COMMIT="${GITHUB_COMMIT}")

# Generate lumax_version.h so bumping Lumax version only recompiles files that include
# lumax_version.h. LUMAX_VERSION_STR was read at the top of this file.
file(WRITE "${CMAKE_BINARY_DIR}/lumax_version.h.tmp"
"/**\n * @file lumax_version.h\n * @brief Generated Lumax version header.\n */\n#pragma once\n#define LUMAX_VERSION \"${LUMAX_VERSION_STR}\"\n")
execute_process(
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_BINARY_DIR}/lumax_version.h.tmp"
        "${CMAKE_BINARY_DIR}/lumax_version.h"
)
file(REMOVE "${CMAKE_BINARY_DIR}/lumax_version.h.tmp")
message("LUMAX_VERSION: ${LUMAX_VERSION_STR}")
