# SPDX-License-Identifier: GPL-3.0-or-later
# The feature plugin interface (docs/specs/plugins.md §3): headers only, part of the Plugin
# Interface (PLUGIN-INTERFACE). Plugins link Owl::Plugin, which brings the shared OwlCore.
add_library(owlplugin INTERFACE)
add_library(Owl::Plugin ALIAS owlplugin)
target_sources(owlplugin INTERFACE
    FILE_SET HEADERS
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/include"
    FILES include/owl/plugin/featureplugin.h)
target_link_libraries(owlplugin INTERFACE Owl::Core Qt6::Core)

