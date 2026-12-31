# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.30) # KSyntaxHighlighting (built at configure time) needs 3.30

# C libraries (libpq, sqlite3) come from the vcpkg manifest when VCPKG_ROOT is set (decision 124).
# Its builtin-baseline in vcpkg.json pins the versions; the checkout only needs to contain it.
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE AND DEFINED ENV{VCPKG_ROOT})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake" CACHE FILEPATH "")
endif()
# Windows: static vcpkg libraries with the dynamic CRT (/MD) that Qt uses — no extra DLLs to ship.
if(CMAKE_HOST_WIN32 AND NOT DEFINED VCPKG_TARGET_TRIPLET)
    set(VCPKG_TARGET_TRIPLET "x64-windows-static-md" CACHE STRING "")
endif()

# The version from git tags and the VERSION file (decision 270); before project(), which takes it.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/OwlVersion.cmake")

project(OwlSql
    VERSION ${OWL_VERSION_CORE}
    DESCRIPTION "Database client for PostgreSQL, MySQL/MariaDB and SQLite"
    HOMEPAGE_URL "https://github.com/alexcrack/owlsql"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# We don't use C++20 modules. CMake >= 3.28 would otherwise scan every source for them with GCC 14+
# (extra build step, and -fmodule-mapper flags in compile_commands.json that clang-tidy rejects).
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

option(OWL_BUILD_TESTS "Build unit tests" ON)
option(OWL_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(OwlCompilerOptions)

# OpenGL through libGL.so.1, as Qt's own libraries link it. With GLVND's development files
# installed, FindOpenGL (which Qt6::Gui pulls in) would otherwise add libOpenGL.so.0 and
# libGLX.so.0 to the binary: libOpenGL.so.0 is missing from many systems, and the AppImage
# doesn't start there (decision 271).
set(OpenGL_GL_PREFERENCE LEGACY)

find_package(Qt6 6.12 REQUIRED COMPONENTS Core Gui Qml Quick QuickControls2 QuickDialogs2 Svg Sql Network LinguistTools)
qt_standard_project_setup(REQUIRES 6.12 I18N_SOURCE_LANGUAGE en)
set(QT_QML_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/qml")

include(OwlDependencies)

add_subdirectory(src)
include(OwlSdk)

# Translations (decision 027): `cmake --build <dir> --target update_translations` runs lupdate.
# English is the source language, so i18n/owlsql_en.ts only carries plural forms; real
# translations are added to I18N_TRANSLATED_LANGUAGES above.
qt_add_translations(TARGETS owlsql
    TS_FILE_BASE owlsql
    TS_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/i18n")

if(OWL_BUILD_TESTS)
    enable_testing()
    add_subdirectory(examples)
    add_subdirectory(tests)
endif()

# The Linux packages (cmake/OwlPackaging.cmake).
include(OwlPackaging)
