# Spec: Versions, releases and packages

Status: in progress (§6): versioning, the Linux packages, the release workflows (slices a–c) and
`--list-plugins` (e) built; the closed plugins' packages, repositories, the Snap, the update
check and crash reports planned (f–l); Windows and macOS postponed. Decisions 267 (license and
distribution), 270 (this spec), 271 (the packages), 272 (the release workflows) and 284 (the
packaging plan).
Covers: where OwlSql's version comes from, the branches and tags of a release, the packages, the
workflows that build and publish them.

---

## 1. Versions

- The version comes from a **git tag** `v<major>.<minor>.<patch>[-<label>]`, following
  [SemVer](https://semver.org/): `v0.9.0-beta.1`, `v0.9.0-rc.1`, `v0.9.0`.
- The **build number** is the number of commits (`git rev-list --count HEAD`); the short commit
  hash goes next to it. About shows `OwlSql 0.9.0` and `Build 1530, 1a2b3c4 (2026-12-28)`.
- Nothing else holds a version: `cmake/OwlVersion.cmake` works it out once, when CMake
  configures, and passes it to `project(VERSION)`, the app (`owl/core/version.h`, generated
  `version.cpp`), the macOS bundle and, with slice b, the packages and their file names.

CMake takes the first of these that applies:

| Case | Example | Version |
|---|---|---|
| `-DOWL_VERSION=…` is set (CI, for a release tag) | `-DOWL_VERSION=v0.9.0-rc.1` | `0.9.0` |
| The commit has a tag `v*` | tag `v0.9.0-rc.1` | `0.9.0` |
| Commits after a beta or RC tag | 12 commits after `v0.9.0-rc.1` | `0.9.0-dev.12` |
| Commits after a stable tag | 3 commits after `v0.9.0` | `0.9.1-dev.3` |
| Commits after a tag, `VERSION` is higher | `VERSION` `0.10.0`, 5 after `v0.9.0-beta.1` | `0.10.0-dev.5` |
| No `v*` tag in the history | `VERSION` contains `0.9.0` | `0.9.0-dev` |

- The `VERSION` file holds the next planned version, `MAJOR.MINOR.PATCH`. Between tags it's used
  when it's higher than the version worked out from the last tag; a tagged commit always gets the
  tag's version. After `release/X.Y` is branched off, `VERSION` on `develop` becomes the next
  version.
- **Releases carry no label.** `-beta.1` or `-rc.1` is in the tag and the GitHub release, not in
  the binary or the file names, so the stable release is the last RC's files, unchanged ("build
  once, promote", §3). Dev builds keep theirs (`0.9.0-dev.12`).
- The build number needs the full history (a shallow clone warns; CI checks out with
  `fetch-depth: 0`), and is at most 65535 (a Windows file version field). `OWL_BUILD_NUMBER` and
  `OWL_COMMIT` set them by hand, e.g. building from a source archive.
- The version is worked out when CMake configures: configure again after new commits or tags.

| Where | Value (0.9.0, build 1530, 1a2b3c4) |
|---|---|
| About, status bar | `0.9.0`; About adds `Build 1530, 1a2b3c4 (2026-12-28)` |
| macOS bundle | `CFBundleShortVersionString` `0.9.0`, `CFBundleVersion` `1530` |
| Packages (slice b) | Debian / RPM `0.9.0+1530`; dev builds `0.9.0~dev.12+1530`, which sorts before `0.9.0+…` |
| File names (slice b) | `OwlSql-0.9.0-1530-x86_64.AppImage`, `owlsql_0.9.0+1530_amd64.deb`, … |

## 2. Branches and channels

- **`develop`**: the default branch, where pull requests land. Its builds are `X.Y.Z-dev.N`.
- **`release/X.Y`**: made by the first RC of X.Y; later RCs, the stable release and its patch
  releases come from it. Fixes land on `develop` and are cherry-picked (`git cherry-pick -x`).
- **`master`**: the latest stable release; it moves only when one is published.
- Channels: **beta** (`vX.Y.Z-beta.N`, from `develop` or `release/X.Y`), **rc**
  (`vX.Y.Z-rc.N`, from `release/X.Y`, or `develop` for the first), **stable** (`vX.Y.Z`, on the
  last RC's commit). The first public release is `v0.9.0-beta.1`.

## 3. Making a release

- **Prepare release** (`.github/workflows/prepare-release.yml`, run by hand from Actions on the
  branch to release from): channel (beta, rc, stable), bump (auto, patch, minor, major) or the
  version itself, dry run. `tools/next-release.py` works out the tag and refuses what the rules
  don't allow:
  - beta on `develop` or `release/X.Y`; rc on `release/X.Y`, or on `develop` for the first RC of a
    version, which creates `release/X.Y` (refused once it exists); no more betas of a version
    once it has an RC; stable only on `release/X.Y`, on the commit of its last RC, which it
    promotes;
  - the version: auto takes `VERSION` if it's higher than the last stable tag, otherwise the
    last stable tag bumped by the commits since (`!` or `BREAKING CHANGE`: major, `feat`:
    minor, else patch); on `release/X.Y` the next patch. patch / minor / major bump the last
    stable tag (only patch on `release/X.Y`). N in `-beta.N` / `-rc.N` counts that version's
    tags. After a version's first RC, `develop` needs a higher `VERSION` for its next beta.

  It shows the version and the notes in the run's summary, then (not in a dry run) pushes
  `release/X.Y` if it creates one, the annotated tag, and runs Release. A stable release then
  adds its notes to `CHANGELOG.md`, in a `chore(release)` commit on its release branch and one on
  `develop` (release branches aren't merged back).
- **Release** (`.github/workflows/release.yml`, on a `v*` tag pushed by hand, or called by Prepare
  release, whose own tag push doesn't start workflows):
  - a beta or RC is built by `packages.yml` with the tag's version (smoke tests included) and
    published at once as a GitHub pre-release;
  - a stable release isn't built: it downloads the last RC's files, checks each against GitHub's
    digest of the RC's asset, and makes a **draft** release whose notes start with the RC it
    promotes. It's published by hand on GitHub after reading them;
  - the title is `OwlSql <version> (build <N>)`, N the build number About shows; every release
    has `OwlSql-<version>-SHA256SUMS.txt` (not signed yet).
- **Release published** (`.github/workflows/release-published.yml`, on the `published` event): a
  stable release that is the newest by version moves `master` to its tag (force push).
- Release notes from git-cliff (`cliff.toml`): new features (`feat`), fixes (`fix`),
  improvements (`perf`), and the pull requests merged. A beta's or RC's notes cover what's new
  since the previous tag in its history; a stable release's since the previous stable one,
  without the commits that one already has as cherry-picks (`git cherry-pick -x`). The first
  release's notes cover the whole history.

## 4. Linux packages

- x86_64, built on Ubuntu 22.04 with GCC 12 (glibc 2.35, GCC 12's libstdc++): Ubuntu 22.04+,
  Debian 12+, Fedora 36+, RHEL 10. Every format carries its own Qt (6.12 is newer than any
  distribution's); the system provides the rest (glibc, X11 / Wayland, OpenGL, fontconfig, D-Bus,
  libsecret).
- **One install tree** for every format (`cmake --install`, the `package` preset):
  - `bin/owlsql` with `qt.conf`, and an `$ORIGIN/../lib` run path;
  - `lib/`: the Qt libraries it needs and ICU; `lib/owlsql/drivers/`: the three database drivers
    (where `AppContext::loadDrivers()` looks, from the binary's real directory: links to it, like
    `/usr/bin/owlsql`, are followed);
  - `plugins/`: the platforms (X11 with its GLX / EGL integrations, Wayland with its shells and
    decorations), the input contexts (compose, IBus), the platform themes (GTK 3, the desktop
    portal), the common image formats, SVG icons, TLS, network information, and of the SQL
    drivers only SQLite (`owlsql.db`, `history.db`);
  - `qml/`: the Qt Quick modules the UI imports, found by qmlimportscanner;
  - `share/`: the desktop file, AppStream metadata (`org.owlsql.OwlSql.metainfo.xml`) and hicolor
    icons.

  Qt's deploy script (`qt_generate_deploy_qml_app_script`) fills it, without what OwlSql never
  loads (other SQL drivers, PDF, the virtual keyboard, Lottie, embedded platforms, sensors,
  multimedia, 3D); the Qt Quick Controls styles but Basic (Controls' fallback) are removed after.
  About 170 MB.
- **Built** by CPack, all three at once: `cmake --build build/package --target package` (or
  `cpack` in the build directory) leaves them in `build/package` (with the External generator's
  `<package>.json`).
- **.deb and .rpm**: the tree under `/opt/owlsql`; the desktop file, metadata and icons move to
  `/usr/share` and `/usr/bin/owlsql` links to the binary (`packaging/linux/cpack-linux.cmake`). The
  version is `0.9.0+1530` (`0.9.0~dev.12+1530` between tags). The .deb's dependencies come from
  dpkg-shlibdeps over every file, the bundled Qt's included; it recommends a Secret Service (GNOME
  Keyring, KWallet, KeePassXC). The .rpm requires what rpmbuild finds, but never the bundled Qt and
  ICU, and provides none of them. `owlsql-extras` (the closed plugins, decision 267) is planned
  as its own .deb and .rpm (slice f).
- **AppImage** (CPack's External generator, `packaging/linux/cpack-appimage.cmake`): the same tree
  as an AppDir's `usr/`, with an `AppRun` script that starts `usr/bin/owlsql`, packed by
  appimagetool 1.9.1 and the type 2 runtime 20251108, both pinned by SHA-256. It also carries
  Kerberos (`libgssapi_krb5` and its five dependencies, from the build machine, run path `$ORIGIN`
  set with patchelf): QtNetwork links it, and minimal systems (a clean Ubuntu 24.04 or Debian 12)
  lack it (decision 273). It needs FUSE 2 on the system, or `APPIMAGE_EXTRACT_AND_RUN=1`.
- File names: `owlsql_0.9.0+1530_amd64.deb`, `owlsql-0.9.0+1530-1.x86_64.rpm`,
  `OwlSql-0.9.0-1530-x86_64.AppImage`.
- **The plugin SDK** (`OwlSql-SDK-0.9.0-1530-linux-x86_64.tar.gz`, specs/plugins.md §5): built in
  the same job (`cmake --build build/package --target sdk`), so its `libowlcore` is the packaged
  one, and released with the packages; a stable release takes its RC's, like the packages.
- **Snap** (slice d, postponed, decision 274): strict confinement, with the password-manager-service, network, ssh-keys and
  personal-files (`~/.ssh`) plugs; SQLite files opened through the desktop portal.
- Published as files of the GitHub release (slice c); OwlSql's own apt / dnf repositories, and
  signing, come later.
- **CI** (`.github/workflows/packages.yml`, on pull requests that change packaging or the build,
  by hand on any branch, and called by the
  release workflow with the tag's version): builds them on `ubuntu-22.04`, checks the install
  tree (`packaging/linux/check-deploy.py`: every library found, nothing needing a glibc newer
  than 2.35, what must ship there and what mustn't absent), validates the desktop file and the
  AppStream metadata, and keeps the three files as an artifact; then installs and starts each on
  clean systems (`packaging/linux/smoke-test.sh`): the .deb on Ubuntu 22.04 and 24.04 and Debian
  12, the .rpm on Fedora 41, the AppImage on Ubuntu 22.04 and 24.04, Debian 12 and Fedora 41.

## 5. Testing

- `tst_version_cmake` (ctest): `cmake/OwlVersion.cmake` against a throwaway git repository — no
  tag yet, on a beta tag, after a beta, after a stable release, a higher `VERSION`,
  `OWL_VERSION` and `OWL_BUILD_NUMBER` set.
- `tst_version`: the generated values' formats. `tst_ui_smoke::shellShortcutsAndCommands`: About
  shows the build number, commit and date.
- `tst_next_release` (ctest, Python's unittest, `tests/tools/test_next_release.py`):
  `tools/next-release.py` in throwaway git repositories with an origin — the first beta from
  `VERSION`, counting betas, the first RC creating `release/X.Y`, the refusals, stable promoting
  the last RC, versions after a stable release, notes ranges and cherry-picks left out.
- The packages (§4): `packaging/linux/check-deploy.py` on the install tree, and
  `packaging/linux/smoke-test.sh`, which installs each package with the system's package manager
  in a clean container: `owlsql --list-plugins` must list the three drivers and exit 0 (no
  feature plugin failed), then OwlSql started under Xvfb must create `owlsql.db`.
- `owlsql --list-plugins` (with `--data-dir`, it touches only that directory; it doesn't hand
  over to a running OwlSql) prints `Drivers: mysql, postgres, sqlite`, a line per loaded feature
  plugin (`Plugin: activity 0.1.0 (Activity Dashboard) <file>`) and one per problem
  (`Problem: …`), and exits 1 when there is a problem (`tst_plugins` checks the lines).

## 6. Slices

- **a.** Versioning: `cmake/OwlVersion.cmake`, `VERSION`, the build in About; `develop` as the
  default branch, CI with the full history. Built. Workflows run on pull requests, by hand and
  weekly on `develop`, not on pushes (decision 275).
- **b.** The install tree with Qt and the driver plugins deployed; AppImage, .deb and .rpm from an
  Ubuntu 22.04 CI job, each smoke-tested on clean systems (decision 271). Built.
- **c.** The release workflows: Prepare release, Release, Release published,
  `tools/next-release.py`, `cliff.toml`, `CHANGELOG.md` (decision 272). Built.
- **d.** The Snap: postponed after the first beta (decision 274); now slice j.
- **e.** `owlsql --list-plugins` for the packages' smoke tests (§5; decision 284), and its
  window counterpart Help → Plugins (specs/plugins.md §3.1, decision 285). Built.

The rest of the packaging work, in order (decision 284):

- **f.** `owlsql-extras` .deb and .rpm, built in the private repository: the closed plugins in
  `/opt/owlsql/lib/owlsql/plugins`, depending on `owlsql` of the exact version (the plugin API
  must match); smoke-tested with both installed.
- **g.** An "OwlSql with extras" AppImage: OwlSql's AppDir with the closed plugins, repacked in
  the private repository.
- **h.** The private repository's release workflow: on an OwlSql release tag, built against that
  release's SDK, its packages attached to OwlSql's GitHub release of the tag.
- **i.** OwlSql's apt and dnf repositories, for `owlsql` and `owlsql-extras`, with signed
  metadata.
- **j.** The Snap (slice d).
- **k.** An update check in the app: a newer release on GitHub, named in the window.
- **l.** Opt-in crash reports.
- Postponed: Windows and macOS builds (with the closed plugins, signed in the private
  repository), Sparkle / WinSparkle and the update feed that checks license keys.
