# SPDX-License-Identifier: GPL-3.0-or-later
# The plugin SDK is complete (specs/plugins.md §5): installed from this build into a throwaway
# directory, it builds the sample plugin on its own (no OwlSql sources on the include path) and
# lints its QML against the SDK's OwlSql.Theme / OwlSql.Style descriptions.
#   -DOWL_BUILD_DIR=<this build> -DOWL_SOURCE_DIR=<OwlSql> -DWORK_DIR=<scratch>
#   -DQT_PREFIX=<Qt> -DGENERATOR=<CMake generator> [-DBUILD_TYPE=<config>]
file(REMOVE_RECURSE "${WORK_DIR}")
set(sdk "${WORK_DIR}/sdk")
set(build "${WORK_DIR}/sample")

function(run what)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE out)
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "${what} failed:\n${out}")
    endif()
endfunction()

run("Installing the SDK" "${CMAKE_COMMAND}" --install "${OWL_BUILD_DIR}" --component sdk
    --prefix "${sdk}")
# It names the OwlSql build it comes from, for plugin packages' dependency.
file(READ "${sdk}/lib/cmake/OwlSqlPlugin/OwlSqlPluginConfig.cmake" config)
foreach(pattern IN ITEMS "set\\(OWL_VERSION \"[0-9]+\\.[0-9]+\\.[0-9]+(-[a-z]+\\.[0-9]+)?\"\\)"
        "set\\(OWL_BUILD_NUMBER [0-9]+\\)"
        "set\\(OWL_PACKAGE_VERSION \"[0-9]+\\.[0-9]+\\.[0-9]+(~[a-z]+\\.[0-9]+)?\\+[0-9]+\"\\)")
    if(NOT config MATCHES "${pattern}")
        message(FATAL_ERROR "The SDK's config doesn't match ${pattern}")
    endif()
endforeach()
run("Configuring the sample plugin" "${CMAKE_COMMAND}" -S "${OWL_SOURCE_DIR}/examples/sample-plugin"
    -B "${build}" -G "${GENERATOR}" "-DCMAKE_PREFIX_PATH=${QT_PREFIX}"
    "-DOwlSqlPlugin_DIR=${sdk}/lib/cmake/OwlSqlPlugin"
    "-DCMAKE_BUILD_TYPE=${BUILD_TYPE}")
run("Building the sample plugin" "${CMAKE_COMMAND}" --build "${build}")
run("Linting its QML" "${CMAKE_COMMAND}" --build "${build}" --target owlsql_sample_plugin_qmllint)
file(GLOB plugin "${build}/plugins/*owlsql_sample_plugin*")
if(NOT plugin)
    message(FATAL_ERROR "No sample plugin in ${build}/plugins")
endif()
# Nothing OwlSql's packages don't bring: GLVND's libOpenGL and libGLX (the SDK's README).
execute_process(COMMAND objdump -p ${plugin} OUTPUT_VARIABLE headers RESULT_VARIABLE status)
if(status EQUAL 0 AND headers MATCHES "NEEDED +lib(OpenGL|GLX)\\.so")
    message(FATAL_ERROR "The sample plugin links GLVND's OpenGL libraries:\n${headers}")
endif()
message(STATUS "The SDK builds the sample plugin: ${plugin}")
