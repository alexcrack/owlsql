# SPDX-License-Identifier: GPL-3.0-or-later
# Test support: the scriptable fake driver, as a static library and as plugin files.

qt_add_library(owl_test_fakedriver STATIC fakedriver.h fakedriver.cpp)
target_include_directories(owl_test_fakedriver PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(owl_test_fakedriver PUBLIC Owl::Core)
set_target_properties(owl_test_fakedriver PROPERTIES POSITION_INDEPENDENT_CODE ON)

set(OWL_TEST_DRIVER_DIR "${CMAKE_BINARY_DIR}/test-drivers" CACHE INTERNAL "")

# owl_add_fake_plugin(<target> <source>): the fake driver as a loadable plugin module.
function(owl_add_fake_plugin target source)
    qt_add_library(${target} MODULE ${source})
    target_link_libraries(${target} PRIVATE owl_test_fakedriver Qt6::Core)
    set_target_properties(${target} PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY "${OWL_TEST_DRIVER_DIR}"
        RUNTIME_OUTPUT_DIRECTORY "${OWL_TEST_DRIVER_DIR}")
endfunction()

owl_add_fake_plugin(owl_fake_driver_plugin fakeplugin.cpp)
owl_add_fake_plugin(owl_fake_driver_plugin_badapi fakeplugin_badapi.cpp)

# Test server settings from the environment (header-only).
add_library(owl_test_server INTERFACE testserver.h)
target_include_directories(owl_test_server INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(owl_test_server INTERFACE Owl::Core)

# The SSH test server (sshtestserver.h): tunnels come from the app layer.
add_library(owl_test_ssh INTERFACE sshtestserver.h)
target_link_libraries(owl_test_ssh INTERFACE owl_test_server owlsql_app)

# Fake feature plugins (tst_plugins), in their own directory.
set(OWL_TEST_PLUGIN_DIR "${CMAKE_BINARY_DIR}/test-plugins" CACHE INTERNAL "")
foreach(variant IN ITEMS ok badapi fail)
    set(target owl_fake_feature_${variant})
    qt_add_library(${target} MODULE fakefeature.cpp)
    target_link_libraries(${target} PRIVATE Owl::Plugin Qt6::Core)
    if(variant STREQUAL "badapi")
        target_compile_definitions(${target} PRIVATE FAKE_FEATURE_BADAPI)
    elseif(variant STREQUAL "fail")
        target_compile_definitions(${target} PRIVATE FAKE_FEATURE_FAIL)
    endif()
    set_target_properties(${target} PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY "${OWL_TEST_PLUGIN_DIR}"
        RUNTIME_OUTPUT_DIRECTORY "${OWL_TEST_PLUGIN_DIR}")
endforeach()
