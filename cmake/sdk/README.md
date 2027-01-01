# OwlSql plugin SDK

What a feature plugin builds against, for the OwlSql release in this archive's name: the plugin
interface's headers, `libowlcore`, a CMake package and the QML type descriptions of the app's
`OwlSql.Theme` and `OwlSql.Style`. The interface is OwlSql's `docs/specs/plugins.md`; its files
are listed in `licenses/PLUGIN-INTERFACE`, and the OwlSql Plugin Exception
(`licenses/LICENSE-EXCEPTION`) lets a plugin that uses only them have any license.

```cmake
set(OpenGL_GL_PREFERENCE LEGACY)              # before Qt: see below
find_package(Qt6 6.12 REQUIRED COMPONENTS Core Qml Quick)
find_package(OwlSqlPlugin 0.9 REQUIRED)       # CMAKE_PREFIX_PATH=<this directory>
owl_add_feature_plugin(myplugin CLASS_NAME MyPlugin SOURCES myplugin.cpp)
qt_add_qml_module(myplugin URI My.Plugin VERSION 1.0 NO_PLUGIN
    IMPORT_PATH "${OWL_SDK_QML_DIR}" QML_FILES MyView.qml)
```

The plugin's JSON has `"pluginApi"` equal to `OWL_PLUGIN_API_VERSION`: OwlSql loads only plugins
built for its own number. `libowlcore` here is for linking; at run time the plugin uses the copy
OwlSql ships. Build with the same Qt minor version and, on Windows, the same compiler as OwlSql.

`OpenGL_GL_PREFERENCE LEGACY` makes Qt's targets link OpenGL as OwlSql and Qt's own libraries do
(`libGL.so.1`). Without it, where GLVND's development files are installed, a plugin linking
`Qt6::Gui` or `Qt6::Quick` also needs `libOpenGL.so.0` and `libGLX.so.0`, which many systems and
OwlSql's packages don't have, and it doesn't load there.

`OWL_VERSION`, `OWL_BUILD_NUMBER` and `OWL_PACKAGE_VERSION` name the OwlSql build this SDK comes
from; a plugin's .deb or .rpm depends on `owlsql` of exactly `OWL_PACKAGE_VERSION`.

Try a plugin: `OWL_PLUGIN_DIR=<the plugin's directory> owlsql`.
