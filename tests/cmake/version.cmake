# SPDX-License-Identifier: GPL-3.0-or-later
# cmake/OwlVersion.cmake against a throwaway git repository (decision 270): no tag yet, a tag, dev
# builds after an RC and after a stable release, a higher VERSION file, OWL_VERSION from CI.
# Run as: cmake -DOWL_SOURCE_DIR=<source> -DWORK_DIR=<empty dir> -P version.cmake

find_program(GIT_EXECUTABLE git REQUIRED)
set(repo "${WORK_DIR}/repo")
file(REMOVE_RECURSE "${repo}")
file(MAKE_DIRECTORY "${repo}")

function(git)
    execute_process(COMMAND ${GIT_EXECUTABLE} -c user.name=t -c user.email=t@example.com
                            -c commit.gpgsign=false -c tag.gpgsign=false ${ARGN}
        WORKING_DIRECTORY "${repo}" RESULT_VARIABLE status OUTPUT_QUIET ERROR_QUIET)
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "git ${ARGN} failed")
    endif()
endfunction()

function(commit)
    git(commit --allow-empty -q -m c)
endfunction()

# Runs OwlVersion.cmake in its own process and checks its results: expect(<display> <build>
# <debian> [OWL_VERSION=...]).
function(expect display build debian)
    set(script "${WORK_DIR}/print.cmake")
    file(WRITE "${script}"
         "cmake_minimum_required(VERSION 3.30)\n"
         "set(OWL_VERSION_SOURCE_DIR \"${repo}\")\n"
         "include(\"${OWL_SOURCE_DIR}/cmake/OwlVersion.cmake\")\n"
         "message(\"RESULT \${OWL_VERSION_DISPLAY} \${OWL_BUILD_NUMBER_VALUE} \${OWL_VERSION_DEBIAN} "
         "\${OWL_VERSION_CORE} \${OWL_PACKAGE_FILE_VERSION}\")\n")
    set(defines)
    foreach(arg IN LISTS ARGN)
        list(APPEND defines "-D${arg}")
    endforeach()
    execute_process(COMMAND ${CMAKE_COMMAND} ${defines} -P "${script}"
        OUTPUT_VARIABLE out ERROR_VARIABLE out RESULT_VARIABLE status)
    string(REGEX MATCH "RESULT [^\n]*" result "${out}")
    if(NOT status EQUAL 0 OR NOT result MATCHES "^RESULT ${display} ${build} ${debian} ")
        message(FATAL_ERROR "expected ${display} ${build} ${debian}, got: ${out}")
    endif()
endfunction()

file(WRITE "${repo}/VERSION" "0.9.0\n")
git(init -q)
git(add VERSION)
git(commit -q -m init)
expect("0.9.0-dev" 1 "0.9.0~dev\\+1")                   # no tag yet

git(tag -a v0.9.0-beta.1 -m b)
expect("0.9.0" 1 "0.9.0\\+1")                           # on a beta: no label in the binary
commit()
commit()
expect("0.9.0-dev.2" 3 "0.9.0~dev.2\\+3")               # after a beta: the same version

git(tag -a v0.9.0 -m s)
commit()
expect("0.9.1-dev.1" 4 "0.9.1~dev.1\\+4")               # after a stable release: the next patch

file(WRITE "${repo}/VERSION" "0.10.0\n")
git(commit -q -a -m bump)
expect("0.10.0-dev.2" 5 "0.10.0~dev.2\\+5")             # VERSION is higher: it wins

expect("0.9.0" 5 "0.9.0\\+5" OWL_VERSION=v0.9.0-rc.2)   # CI sets the tag's version
expect("0.10.0-dev.2" 42 "0.10.0~dev.2\\+42" OWL_BUILD_NUMBER=42)

message(STATUS "OwlVersion.cmake: all cases pass")
