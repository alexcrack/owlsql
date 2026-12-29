# OwlSql's version, worked out once from git (docs/specs/releases.md §1, decision 270).
#
# Where it comes from, first match wins:
#   1. -DOWL_VERSION=0.9.0-rc.1 (or v0.9.0-rc.1): set by CI for a release tag.
#   2. A tag v<major>.<minor>.<patch>[-<label>] on the commit being built: that version.
#   3. Commits after such a tag: a dev version, e.g. 0.9.0-dev.12 (after v0.9.0-rc.1) or
#      0.9.1-dev.3 (after the stable v0.9.0). If the VERSION file holds a higher version, that one
#      is used instead: after release/0.9 is branched off, VERSION on develop becomes 0.10.0 and
#      its builds 0.10.0-dev.N.
#   4. No such tag yet: the next planned version from the VERSION file, as 0.9.0-dev.
#
# The binary carries only MAJOR.MINOR.PATCH and the build number: a beta's or an RC's label
# (-beta.1, -rc.1) isn't in it, so an RC can be promoted to the stable release unchanged. Dev
# builds keep their -dev.N label.
#
# Build number: the commit count (git rev-list --count HEAD), which only grows along a branch and
# is the same whenever the same commit is built. Needs the full history: in CI, actions/checkout
# with fetch-depth: 0. Override with -DOWL_BUILD_NUMBER=<n>.
# Commit: the short hash, shown next to the build number. Override with -DOWL_COMMIT=<hash>.
#
# Also runs as a script (cmake -P) with OWL_VERSION_SOURCE_DIR set, for tests/cmake/version.cmake.
# Writes <build>/owl-version.env with the values below for scripts and CI.
#
# Sets:
#   OWL_VERSION_MAJOR, _MINOR, _PATCH   0, 9, 0
#   OWL_VERSION_CORE                    0.9.0               project(VERSION), macOS short version
#   OWL_VERSION_LABEL                   rc.1 / dev.12 / ""  the tag's or the dev label
#   OWL_VERSION_DISPLAY                 0.9.0 / 0.9.0-dev.12  in the app
#   OWL_BUILD_NUMBER_VALUE              1530
#   OWL_COMMIT_VALUE                    1a2b3c4
#   OWL_COMMIT_DATE                     2026-12-28
#   OWL_VERSION_NUMERIC                 0.9.0.1530          Windows file version
#   OWL_VERSION_DEBIAN                  0.9.0+1530, 0.9.0~dev.12+1530
#   OWL_PACKAGE_FILE_VERSION            0.9.0-1530, 0.9.0-dev.12-1530  file names

if(NOT OWL_VERSION_SOURCE_DIR)
    set(OWL_VERSION_SOURCE_DIR "${CMAKE_SOURCE_DIR}")
endif()

find_program(GIT_EXECUTABLE git)

function(_owl_git out)
    set(${out} "" PARENT_SCOPE)
    if(GIT_EXECUTABLE)
        execute_process(
            COMMAND ${GIT_EXECUTABLE} ${ARGN}
            WORKING_DIRECTORY ${OWL_VERSION_SOURCE_DIR}
            OUTPUT_VARIABLE result
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
            RESULT_VARIABLE status)
        if(status EQUAL 0)
            set(${out} "${result}" PARENT_SCOPE)
        endif()
    endif()
endfunction()

# MAJOR.MINOR.PATCH and an optional label from a version or tag; <prefix>_OK FALSE if it isn't one.
function(_owl_parse_version text prefix)
    if(text MATCHES "^v?([0-9]+)\\.([0-9]+)\\.([0-9]+)(-([0-9A-Za-z.-]+))?$")
        set(${prefix}_MAJOR ${CMAKE_MATCH_1} PARENT_SCOPE)
        set(${prefix}_MINOR ${CMAKE_MATCH_2} PARENT_SCOPE)
        set(${prefix}_PATCH ${CMAKE_MATCH_3} PARENT_SCOPE)
        set(${prefix}_LABEL "${CMAKE_MATCH_5}" PARENT_SCOPE)
        set(${prefix}_OK TRUE PARENT_SCOPE)
    else()
        set(${prefix}_OK FALSE PARENT_SCOPE)
    endif()
endfunction()

# The next planned version from the VERSION file: <prefix>_MAJOR, _MINOR, _PATCH, _CORE.
function(_owl_read_version_file prefix)
    file(READ "${OWL_VERSION_SOURCE_DIR}/VERSION" text)
    string(STRIP "${text}" text)
    _owl_parse_version("${text}" v)
    if(NOT v_OK OR NOT v_LABEL STREQUAL "")
        message(FATAL_ERROR "VERSION '${text}' isn't MAJOR.MINOR.PATCH")
    endif()
    set(${prefix}_MAJOR ${v_MAJOR} PARENT_SCOPE)
    set(${prefix}_MINOR ${v_MINOR} PARENT_SCOPE)
    set(${prefix}_PATCH ${v_PATCH} PARENT_SCOPE)
    set(${prefix}_CORE "${v_MAJOR}.${v_MINOR}.${v_PATCH}" PARENT_SCOPE)
endfunction()

# The version
set(OWL_VERSION "" CACHE STRING "Release version from the tag, e.g. 0.9.0-rc.1 (CI); empty: from git")

if(OWL_VERSION)
    _owl_parse_version("${OWL_VERSION}" _v)
    if(NOT _v_OK)
        message(FATAL_ERROR "OWL_VERSION '${OWL_VERSION}' isn't MAJOR.MINOR.PATCH[-label]")
    endif()
    set(_source "OWL_VERSION")
else()
    # e.g. v0.9.0-rc.1-12-g1a2b3c4: the tag, the commits since, the hash
    _owl_git(_describe describe --tags --long --abbrev=7 --match "v[0-9]*.[0-9]*.[0-9]*")
    if(_describe MATCHES "^(.+)-([0-9]+)-g[0-9a-f]+$")
        set(_tag "${CMAKE_MATCH_1}")
        set(_distance ${CMAKE_MATCH_2})
        _owl_parse_version("${_tag}" _v)
    else()
        set(_v_OK FALSE)
    endif()

    if(_v_OK AND _distance EQUAL 0)
        set(_source "tag ${_tag}")
    elseif(_v_OK)
        # After a stable release the next one is at least a patch release; after a beta or an RC,
        # it's the same version.
        if(_v_LABEL STREQUAL "")
            math(EXPR _v_PATCH "${_v_PATCH} + 1")
        endif()
        set(_v_LABEL "dev.${_distance}")
        set(_source "${_distance} commit(s) after tag ${_tag}")

        # The next version planned in VERSION wins if it's higher.
        _owl_read_version_file(_next)
        if(_next_CORE VERSION_GREATER "${_v_MAJOR}.${_v_MINOR}.${_v_PATCH}")
            set(_v_MAJOR ${_next_MAJOR})
            set(_v_MINOR ${_next_MINOR})
            set(_v_PATCH ${_next_PATCH})
            set(_source "${_source}, VERSION file ${_next_CORE} is higher")
        endif()
    else()
        _owl_read_version_file(_v)
        set(_v_LABEL "dev")
        set(_source "no v* tag yet, VERSION file")
    endif()
endif()

set(OWL_VERSION_MAJOR ${_v_MAJOR})
set(OWL_VERSION_MINOR ${_v_MINOR})
set(OWL_VERSION_PATCH ${_v_PATCH})
set(OWL_VERSION_CORE "${_v_MAJOR}.${_v_MINOR}.${_v_PATCH}")
set(OWL_VERSION_LABEL "${_v_LABEL}")

# Releases (beta, rc, stable) show the plain version; dev builds keep their label.
if(OWL_VERSION_LABEL MATCHES "^dev")
    set(OWL_VERSION_DISPLAY "${OWL_VERSION_CORE}-${OWL_VERSION_LABEL}")
else()
    set(OWL_VERSION_DISPLAY "${OWL_VERSION_CORE}")
endif()

# Build number and commit
set(OWL_BUILD_NUMBER "" CACHE STRING "Build number; empty: the commit count")
set(OWL_COMMIT "" CACHE STRING "Short commit hash; empty: from git")

if(OWL_BUILD_NUMBER)
    set(_build ${OWL_BUILD_NUMBER})
else()
    _owl_git(_shallow rev-parse --is-shallow-repository)
    if(_shallow STREQUAL "true")
        message(WARNING "Shallow clone: the commit count isn't the build number. Fetch the full "
                        "history (actions/checkout: fetch-depth: 0) or set OWL_BUILD_NUMBER.")
    endif()
    _owl_git(_build rev-list --count HEAD)
    if(_build STREQUAL "")
        set(_build 0)
    endif()
endif()
if(NOT _build MATCHES "^[0-9]+$" OR _build GREATER 65535)
    message(FATAL_ERROR "Build number '${_build}' must be a number up to 65535 (Windows file version)")
endif()

if(OWL_COMMIT)
    set(_commit "${OWL_COMMIT}")
else()
    _owl_git(_commit rev-parse --short=7 HEAD)
    if(_commit STREQUAL "")
        set(_commit "unknown")
    endif()
endif()

_owl_git(_date log -1 --format=%cs)
if(_date STREQUAL "")
    string(TIMESTAMP _date "%Y-%m-%d" UTC)
endif()

# Cache values set by the user stay; these are the results.
set(OWL_BUILD_NUMBER_VALUE ${_build})
set(OWL_COMMIT_VALUE "${_commit}")
set(OWL_COMMIT_DATE "${_date}")

# Derived formats
set(OWL_VERSION_NUMERIC "${OWL_VERSION_CORE}.${_build}")
if(OWL_VERSION_LABEL MATCHES "^dev")
    # "~" sorts before the release in dpkg and rpm: 0.9.0~dev.12+1530 < 0.9.0+1531
    set(OWL_VERSION_DEBIAN "${OWL_VERSION_CORE}~${OWL_VERSION_LABEL}+${_build}")
else()
    set(OWL_VERSION_DEBIAN "${OWL_VERSION_CORE}+${_build}")
endif()
set(OWL_PACKAGE_FILE_VERSION "${OWL_VERSION_DISPLAY}-${_build}")

message(STATUS "OwlSql ${OWL_VERSION_DISPLAY} (build ${_build}, ${_commit}) from ${_source}")

# For scripts and CI (packaging/linux/make-appimage.sh, the release workflows): shell assignments.
if(NOT CMAKE_SCRIPT_MODE_FILE)
    file(WRITE "${CMAKE_BINARY_DIR}/owl-version.env"
        "OWL_VERSION_DISPLAY=${OWL_VERSION_DISPLAY}\n"
        "OWL_VERSION_CORE=${OWL_VERSION_CORE}\n"
        "OWL_BUILD_NUMBER=${_build}\n"
        "OWL_COMMIT=${_commit}\n"
        "OWL_VERSION_DEBIAN=${OWL_VERSION_DEBIAN}\n"
        "OWL_PACKAGE_FILE_VERSION=${OWL_PACKAGE_FILE_VERSION}\n")
endif()
