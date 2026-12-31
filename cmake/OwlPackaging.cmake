# SPDX-License-Identifier: GPL-3.0-or-later
# The Linux packages (specs/releases.md §4, decision 271), all three from the same install tree with
# its own Qt: `cmake --build <build> --target package` (or `cpack` in the build directory), with
# the `package` preset (-DCMAKE_INSTALL_PREFIX=/opt/owlsql).
# - .deb and .rpm: the tree under /opt/owlsql; packaging/linux/cpack-linux.cmake moves the desktop
#   file, icons and AppStream metadata to /usr/share and links /usr/bin/owlsql.
# - AppImage: CPack's External generator runs packaging/linux/cpack-appimage.cmake on the tree.

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    return()
endif()

set(CPACK_PACKAGE_NAME owlsql)
set(CPACK_PACKAGE_VENDOR OwlSql)
set(CPACK_PACKAGE_CONTACT "OwlSql <https://github.com/alexcrack/owlsql/issues>")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Database client for PostgreSQL, MySQL / MariaDB and SQLite")
set(CPACK_PACKAGE_DESCRIPTION
    "OwlSql browses, queries and edits PostgreSQL, MySQL / MariaDB and SQLite databases. Edits to\
 data and structure are staged and shown as SQL before they run.")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/alexcrack/owlsql")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_SOURCE_DIR}/LICENSE")
# 0.9.0+1530, 0.9.0~dev.12+1530 (cmake/OwlVersion.cmake): a dev build sorts before its release.
set(CPACK_PACKAGE_VERSION "${OWL_VERSION_DEBIAN}")
set(CPACK_PACKAGING_INSTALL_PREFIX "${CMAKE_INSTALL_PREFIX}")
set(CPACK_STRIP_FILES ON)
set(CPACK_PRE_BUILD_SCRIPTS "${CMAKE_SOURCE_DIR}/packaging/linux/cpack-linux.cmake")
set(CPACK_GENERATOR DEB RPM External)
# One install of everything but the components left out of it (the plugin SDK: cmake/OwlSdk.cmake),
# staged as one tree: the AppImage script expects <staging>/<prefix>/bin/owlsql.
set(CPACK_MONOLITHIC_INSTALL ON)

# The AppImage (packaging/linux/cpack-appimage.cmake). The External generator also writes its
# metadata, <package>.json, next to the packages.
set(CPACK_EXTERNAL_ENABLE_STAGING ON)
set(CPACK_EXTERNAL_PACKAGE_SCRIPT "${CMAKE_SOURCE_DIR}/packaging/linux/cpack-appimage.cmake")
set(CPACK_OWL_APPIMAGE_TOOLS_DIR "${CMAKE_BINARY_DIR}/_appimage_tools")
set(CPACK_OWL_PACKAGE_FILE_VERSION "${OWL_PACKAGE_FILE_VERSION}")

# Debian, Ubuntu: dependencies of every ELF file found by dpkg-shlibdeps, the bundled Qt's
# included (its libraries are in <prefix>/lib, a private directory).
set(CPACK_DEBIAN_PACKAGE_VERSION "${OWL_VERSION_DEBIAN}")
set(CPACK_DEBIAN_PACKAGE_RELEASE "")
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_DEBIAN_PACKAGE_SECTION database)
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS_PRIVATE_DIRS "${CMAKE_INSTALL_PREFIX}/lib")
# The keychain: libsecret (linked) talks to a Secret Service, which GNOME Keyring or KWallet
# provide; not a hard dependency, a headless machine has none.
set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "gnome-keyring | kwalletmanager | keepassxc")
set(CPACK_DEBIAN_PACKAGE_GENERATE_SHLIBS OFF)

# Fedora, RHEL, openSUSE: rpmbuild finds the system dependencies; the bundled Qt and ICU are
# neither required from nor provided to the system.
set(CPACK_RPM_PACKAGE_VERSION "${OWL_VERSION_DEBIAN}")
set(CPACK_RPM_PACKAGE_RELEASE 1)
set(CPACK_RPM_FILE_NAME RPM-DEFAULT)
set(CPACK_RPM_PACKAGE_LICENSE "GPL-3.0-or-later WITH LicenseRef-OwlSql-Plugin-Exception")
set(CPACK_RPM_PACKAGE_GROUP "Applications/Databases")
set(CPACK_RPM_PACKAGE_RELOCATABLE OFF)
set(CPACK_RPM_PACKAGE_AUTOREQPROV ON)
set(CPACK_RPM_SPEC_MORE_DEFINE
    "%global __requires_exclude ^lib(Qt6|icu|owlcore)[^ ]*\\\\.so.*$
%global __provides_exclude_from ^${CMAKE_INSTALL_PREFIX}/.*$
%define _build_id_links none")
# /usr/bin, /usr/share and its directories belong to the system's packages, not OwlSql's.
set(CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION
    /opt /usr/bin /usr/share/applications /usr/share/metainfo /usr/share/icons
    /usr/share/icons/hicolor)
foreach(size 16x16 24x24 32x32 48x48 64x64 128x128 256x256 512x512 scalable)
    list(APPEND CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION
        /usr/share/icons/hicolor/${size} /usr/share/icons/hicolor/${size}/apps)
endforeach()

include(CPack)
