# SPDX-License-Identifier: GPL-3.0-or-later
# Run by CPack (CPACK_PRE_BUILD_SCRIPTS) on the staged install tree of the .deb and .rpm, before it
# packs it (cmake/OwlPackaging.cmake): the desktop file, AppStream metadata and icons move from
# /opt/owlsql/share to /usr/share, where desktops look for them, and /usr/bin/owlsql links to the
# binary, which the desktop file's Exec=owlsql starts.

# The AppImage (the External generator) keeps them in its AppDir.
if(CPACK_GENERATOR STREQUAL "External")
    return()
endif()

foreach(root IN LISTS CPACK_TEMPORARY_INSTALL_DIRECTORY)
    set(prefix "${root}${CPACK_PACKAGING_INSTALL_PREFIX}")
    if(NOT EXISTS "${prefix}/bin/owlsql")
        message(FATAL_ERROR "No ${prefix}/bin/owlsql: configure with -DCMAKE_INSTALL_PREFIX=/opt/owlsql")
    endif()
    file(MAKE_DIRECTORY "${root}/usr/share" "${root}/usr/bin")
    foreach(dir applications metainfo icons)
        file(RENAME "${prefix}/share/${dir}" "${root}/usr/share/${dir}")
    endforeach()
    file(REMOVE_RECURSE "${prefix}/share")
    file(CREATE_LINK "${CPACK_PACKAGING_INSTALL_PREFIX}/bin/owlsql" "${root}/usr/bin/owlsql" SYMBOLIC)
    message(STATUS "Moved the desktop integration to /usr/share, linked /usr/bin/owlsql")
endforeach()
