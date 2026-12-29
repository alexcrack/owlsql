# Spec: Versions, releases and packages

Status: in progress (§6): versioning built (slice a); packages, the release workflows and the
Snap to come. Decisions 267 (license and distribution) and 270 (this spec).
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

## 3. Making a release (slice c)

- **Prepare release** (a workflow run by hand, on the branch to release from): channel, bump
  (auto from the commit types, or patch / minor / major) or the version itself, dry run. It works
  out the next version (`tools/next-release.py`), shows the release notes, tags, creates
  `release/X.Y` for the first RC, and adds a stable release's notes to `CHANGELOG.md`.
- **Release** (on the tag): a beta or RC is built with the tag's version and published as a
  GitHub pre-release; a stable release isn't built: it takes the last RC's files, checks they're
  byte for byte the RC's, and makes a **draft** release, published by hand on GitHub after reading
  its notes; publishing it moves `master` to its tag (a workflow on the release's `published`
  event). Every release has `OwlSql-<version>-SHA256SUMS.txt` (not signed yet).
- Release notes from git-cliff (`cliff.toml`): new features (`feat`), fixes (`fix`),
  improvements (`perf`), and the pull requests merged.

## 4. Linux packages (slice b)

- x86_64, built on Ubuntu 22.04 (glibc 2.35): Ubuntu 22.04+, Debian 12+, Fedora 36+, RHEL 10.
  Every format carries its own Qt (6.12 is newer than any distribution's).
- **AppImage**: one file.
- **.deb and .rpm**: everything under `/opt/owlsql` (Qt, its plugins and QML, the driver
  plugins next to the binary), a `/usr/bin/owlsql` link, the desktop file and icons in
  `/usr/share`. `owlsql-extras` (the closed plugins, decision 267) comes with the feature plugins.
- **Snap** (slice d): strict confinement, with the password-manager-service, network, ssh-keys and
  personal-files (`~/.ssh`) plugs; SQLite files opened through the desktop portal.
- Published as files of the GitHub release; OwlSql's own apt / dnf repositories, and signing,
  come later.

## 5. Testing

- `tst_version_cmake` (ctest): `cmake/OwlVersion.cmake` against a throwaway git repository — no
  tag yet, on a beta tag, after a beta, after a stable release, a higher `VERSION`,
  `OWL_VERSION` and `OWL_BUILD_NUMBER` set.
- `tst_version`: the generated values' formats. `tst_ui_smoke::shellShortcutsAndCommands`: About
  shows the build number, commit and date.

## 6. Slices

- **a.** Versioning: `cmake/OwlVersion.cmake`, `VERSION`, the build in About; `develop` as the
  default branch, CI on `develop`, `master` and `release/**` with the full history. Built.
- **b.** The `/opt/owlsql` install with Qt and the driver plugins deployed; AppImage, .deb and
  .rpm from an Ubuntu 22.04 CI job.
- **c.** The release workflows: Prepare release, Release, `tools/next-release.py`, `cliff.toml`,
  `CHANGELOG.md`.
- **d.** The Snap.
