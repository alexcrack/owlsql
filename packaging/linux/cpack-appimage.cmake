# SPDX-License-Identifier: GPL-3.0-or-later
# The AppImage, made by CPack's External generator (CPACK_EXTERNAL_PACKAGE_SCRIPT,
# cmake/OwlPackaging.cmake) next to the .deb and .rpm: `cmake --build <build> --target package`.
#
# CPack has staged the install tree (the same as the .deb's /opt/owlsql, Qt included); it becomes
# the AppDir's usr/, with an AppRun script, the desktop file and the icon at its root, and is packed
# by appimagetool and the AppImage runtime, both pinned by version and SHA-256 below and kept in
# <build>/_appimage_tools between runs. The file is named like the other packages:
# OwlSql-<version>-<build>-x86_64.AppImage.

set(appimagetool_url
    https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage)
set(appimagetool_sha ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0)
set(runtime_url https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64)
set(runtime_sha 2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d)

set(tools "${CPACK_OWL_APPIMAGE_TOOLS_DIR}")
foreach(tool appimagetool runtime)
    set(file "${tools}/${tool}")
    if(EXISTS "${file}")
        file(SHA256 "${file}" sha)
    endif()
    if(NOT EXISTS "${file}" OR NOT sha STREQUAL "${${tool}_sha}")
        message(STATUS "Downloading ${${tool}_url}")
        file(DOWNLOAD "${${tool}_url}" "${file}" EXPECTED_HASH SHA256=${${tool}_sha} STATUS status)
        list(GET status 0 code)
        if(NOT code EQUAL 0)
            message(FATAL_ERROR "Couldn't download ${${tool}_url}: ${status}")
        endif()
    endif()
endforeach()
file(CHMOD "${tools}/appimagetool" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ
     GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)

set(staged "${CPACK_TEMPORARY_DIRECTORY}${CPACK_PACKAGING_INSTALL_PREFIX}")
if(NOT EXISTS "${staged}/bin/owlsql")
    message(FATAL_ERROR "No ${staged}/bin/owlsql in CPack's staging directory")
endif()
set(appdir "${CPACK_TOPLEVEL_DIRECTORY}/OwlSql.AppDir")
file(REMOVE_RECURSE "${appdir}")
file(MAKE_DIRECTORY "${appdir}")
file(RENAME "${staged}" "${appdir}/usr")

# System libraries the bundled Qt needs that minimal systems lack (the .deb and .rpm depend on
# them instead): Kerberos, which QtNetwork links for Negotiate authentication. Taken from the build
# machine with their own dependencies, each with the run path $ORIGIN so they find each other.
set(bundled_system_libs
    libgssapi_krb5.so.2 libkrb5.so.3 libk5crypto.so.3 libkrb5support.so.0 libcom_err.so.2
    libkeyutils.so.1)
find_program(patchelf patchelf)
if(NOT patchelf)
    message(FATAL_ERROR "The AppImage needs patchelf (apt install patchelf, or pip install patchelf)")
endif()
execute_process(COMMAND ldconfig -p OUTPUT_VARIABLE ldconfig COMMAND_ERROR_IS_FATAL ANY)
foreach(lib IN LISTS bundled_system_libs)
    string(REPLACE "." "\\." pattern "${lib}")
    if(NOT ldconfig MATCHES "[\t ]${pattern} \\([^)]*x86-64[^)]*\\) => ([^\n]+)")
        message(FATAL_ERROR "${lib} isn't on this system (Kerberos: libgssapi-krb5-2 or krb5-libs)")
    endif()
    file(REAL_PATH "${CMAKE_MATCH_1}" source)
    file(COPY_FILE "${source}" "${appdir}/usr/lib/${lib}")
    execute_process(COMMAND "${patchelf}" --set-rpath "$ORIGIN" "${appdir}/usr/lib/${lib}"
                    COMMAND_ERROR_IS_FATAL ANY)
endforeach()

# Starts usr/bin/owlsql with its own path as argv[0].
file(WRITE "${appdir}/AppRun"
     "#!/bin/sh\nhere=$(dirname \"$(readlink -f \"$0\")\")\nexec \"$here/usr/bin/owlsql\" \"$@\"\n")
file(CHMOD "${appdir}/AppRun" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ
     GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
file(COPY "${appdir}/usr/share/applications/org.owlsql.OwlSql.desktop"
     "${appdir}/usr/share/icons/hicolor/256x256/apps/org.owlsql.OwlSql.png"
     DESTINATION "${appdir}")
file(CREATE_LINK org.owlsql.OwlSql.png "${appdir}/.DirIcon" SYMBOLIC)

set(appimage "${CPACK_TOPLEVEL_DIRECTORY}/OwlSql-${CPACK_OWL_PACKAGE_FILE_VERSION}-x86_64.AppImage")
# APPIMAGE_EXTRACT_AND_RUN: appimagetool is itself an AppImage, and containers have no FUSE.
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env ARCH=x86_64 APPIMAGE_EXTRACT_AND_RUN=1
            "${tools}/appimagetool" --no-appstream --runtime-file "${tools}/runtime"
            "${appdir}" "${appimage}"
    OUTPUT_VARIABLE output ERROR_VARIABLE output RESULT_VARIABLE result)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "appimagetool failed (${result}):\n${output}")
endif()
set(CPACK_EXTERNAL_BUILT_PACKAGES "${appimage}")
