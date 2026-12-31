# SPDX-License-Identifier: GPL-3.0-or-later
find_package(Qt6 REQUIRED COMPONENTS Test)

# Test strings are not user-facing.
set_directory_properties(PROPERTIES QT_EXCLUDE_FROM_TRANSLATION ON)

# owl_add_unit_test(<name> SOURCES ... [LIBS ...])
function(owl_add_unit_test name)
    cmake_parse_arguments(ARG "" "" "SOURCES;LIBS" ${ARGN})
    qt_add_executable(${name} ${ARG_SOURCES})
    target_link_libraries(${name} PRIVATE Qt6::Test ${ARG_LIBS})
    owl_set_target_options(${name})
    owl_copy_core_dll(${name})
    add_test(NAME ${name} COMMAND ${name})
endfunction()

# owl_add_server_runs(<test> [LABELS ...] RUNS <name>=<URL variable> ...): labels <test> as an
# integration test and registers one more run per extra server; each run reads its URL from the
# named variable (OWL_TEST_URL_VAR, see tests/support/testserver.h).
function(owl_add_server_runs test)
    cmake_parse_arguments(ARG "" "" "LABELS;RUNS" ${ARGN})
    set(labels integration ${ARG_LABELS})
    set_tests_properties(${test} PROPERTIES LABELS "${labels}")
    foreach(run IN LISTS ARG_RUNS)
        string(REPLACE "=" ";" parts "${run}")
        list(GET parts 0 name)
        list(GET parts 1 variable)
        add_test(NAME ${name} COMMAND ${test})
        set_tests_properties(${name} PROPERTIES LABELS "${labels}"
            ENVIRONMENT "OWL_TEST_URL_VAR=${variable}")
    endforeach()
endfunction()

add_subdirectory(support)
add_subdirectory(unit)
add_subdirectory(integration)
add_subdirectory(conformance)

# cmake/OwlVersion.cmake against a throwaway git repository (decision 270).
add_test(NAME tst_version_cmake
    COMMAND ${CMAKE_COMMAND} -DOWL_SOURCE_DIR=${CMAKE_SOURCE_DIR}
        -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/version_cmake -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/version.cmake)

# The plugin SDK builds the sample plugin on its own (cmake/OwlSdk.cmake; Linux, as released).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    get_filename_component(owl_qt_prefix "${Qt6_DIR}/../../.." ABSOLUTE)
    add_test(NAME tst_sdk_sample
        COMMAND ${CMAKE_COMMAND} -DOWL_BUILD_DIR=${CMAKE_BINARY_DIR}
            -DOWL_SOURCE_DIR=${PROJECT_SOURCE_DIR} -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/sdk_sample
            -DQT_PREFIX=${owl_qt_prefix} -DGENERATOR=${CMAKE_GENERATOR}
            -DBUILD_TYPE=${CMAKE_BUILD_TYPE} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/sdk.cmake)
    # It installs owlcore and the QML modules' descriptions: built by then (ctest runs after).
    set_tests_properties(tst_sdk_sample PROPERTIES LABELS sdk TIMEOUT 600)
endif()

# tools/next-release.py (the Prepare release workflow) against throwaway git repositories.
find_package(Python3 3.10 COMPONENTS Interpreter)
if(Python3_FOUND)
    add_test(NAME tst_next_release
        COMMAND ${Python3_EXECUTABLE} -m unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR}/tools)
endif()
