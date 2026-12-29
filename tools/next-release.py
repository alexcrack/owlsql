#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Works out the next release for the Prepare release workflow (specs/releases.md §3).

    next-release.py --channel beta|rc|stable [--bump auto|patch|minor|major] [--version X.Y.Z]
        The next tag on the current branch, e.g. v2.1.0-rc.2. Fails with a message if the
        release isn't allowed there.
    next-release.py --range-for v2.1.0-rc.2
        The commit range for that tag's release notes, e.g. v2.1.0-rc.1..v2.1.0-rc.2.
    next-release.py --rc-for v2.1.0
        The RC a stable tag promotes: the last RC of that version, on the same commit. Fails if
        there's none (the stable release reuses its packages, it isn't built).

Prints key=value lines (for $GITHUB_OUTPUT). Uses only git.

Rules:
- beta: on develop or release/X.Y. rc: on release/X.Y, or on develop for the first RC, which
  creates release/X.Y. stable: on release/X.Y, on the commit of the last RC, which it promotes.
- The version (X.Y.Z): --version, else from --bump:
  - auto: the VERSION file if it's higher than the last stable tag; otherwise the last stable tag
    bumped by the commits since (breaking: major, feat: minor, else patch). On release/X.Y: the
    next patch.
  - patch, minor, major: bumps the last stable tag (minor and major not on release/X.Y).
- beta and rc get -beta.N / -rc.N, N counted from the existing tags of that version.
"""

import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

TAG_RE = re.compile(r"^v(\d+)\.(\d+)\.(\d+)(?:-(beta|rc)\.(\d+))?$")
RELEASE_BRANCH_RE = re.compile(r"^release/(\d+)\.(\d+)$")
CHANNEL_ORDER = {"beta": 0, "rc": 1, None: 2}


class ReleaseError(Exception):
    pass


def git(*args, check=True):
    result = subprocess.run(["git", *args], capture_output=True, text=True)
    if check and result.returncode != 0:
        raise ReleaseError(f"git {' '.join(args)}: {result.stderr.strip()}")
    return result.stdout.strip() if result.returncode == 0 else None


def parse_tag(tag):
    """(core, channel, n) of a v* tag, or None."""
    m = TAG_RE.match(tag)
    if not m:
        return None
    core = tuple(int(x) for x in m.group(1, 2, 3))
    return core, m.group(4), int(m.group(5)) if m.group(5) else 0


def fmt(core):
    return ".".join(str(x) for x in core)


def parse_core(text, what):
    m = re.match(r"^v?(\d+)\.(\d+)\.(\d+)$", text.strip())
    if not m:
        raise ReleaseError(f"{what} '{text.strip()}' isn't MAJOR.MINOR.PATCH")
    return tuple(int(x) for x in m.groups())


def all_tags():
    """{tag: (core, channel, n)} for every v* tag in the repository."""
    out = git("tag", "--list", "v*")
    return {t: p for t in out.splitlines() if (p := parse_tag(t))}


def reachable_tags(rev):
    out = git("tag", "--list", "v*", "--merged", rev)
    return {t: p for t in out.splitlines() if (p := parse_tag(t))}


def sort_key(parsed):
    core, channel, n = parsed
    return core, CHANNEL_ORDER[channel], n


def last_stable(tags):
    stable = [(p[0], t) for t, p in tags.items() if p[1] is None]
    return max(stable) if stable else (None, None)


def remote_branch_exists(name):
    return bool(git("ls-remote", "--heads", "origin", name, check=False))


def commits_bump(since_tag):
    """The part the commits since since_tag bump, by their Conventional Commits types."""
    log = git("log", "--no-merges", "--format=%s%n%b%x00", f"{since_tag}..HEAD")
    part = "patch"
    for message in log.split("\0"):
        subject = message.strip().split("\n")[0]
        if re.match(r"^\w+(\([^)]*\))?!:", subject) or "BREAKING CHANGE" in message:
            return "major"
        if re.match(r"^feat(\([^)]*\))?:", subject):
            part = "minor"
    return part


def bump(core, part):
    major, minor, patch = core
    if part == "major":
        return major + 1, 0, 0
    if part == "minor":
        return major, minor + 1, 0
    return major, minor, patch + 1


def notes_start(rev, tag_parsed):
    """The tag the release notes of a release at rev start after."""
    # A stable release lists everything since the previous stable one; beta and rc only what's
    # new since the previous v* tag (rc.2: since rc.1).
    # Tags on rev itself don't count (a stable tag sits on its RC's commit).
    sha = git("rev-parse", f"{rev}^{{commit}}")
    previous = {t: p for t, p in reachable_tags(sha).items()
                if git("rev-parse", f"{t}^{{commit}}") != sha}
    if tag_parsed[1] is None:
        previous = {t: p for t, p in previous.items() if p[1] is None}
    if previous:
        return max(previous, key=lambda t: sort_key(previous[t]))
    # None in rev's history: the first release of a new version on develop, or on a release/X.Y
    # branched from it. release/X.Y isn't merged back into develop (its fixes are cherry-picked),
    # so the last stable release isn't in develop's history: start after the newest stable tag
    # of a lower version. No release before at all: the whole history.
    return last_stable({t: p for t, p in all_tags().items() if p[0] < tag_parsed[0]})[1] or ""


def cherry_picked_from(rev_range):
    """{commit: [source commits]} of the commits in rev_range with a 'cherry picked from' line."""
    out = git("log", "--no-merges", "--format=%H%x00%B%x01", rev_range)
    picks = {}
    for entry in out.split("\x01"):
        sha, _, body = entry.strip().partition("\x00")
        sources = re.findall(r"\(cherry picked from commit ([0-9a-f]{7,40})\)", body)
        if sha and sources:
            picks[sha] = sources
    return picks


def shipped_commits(start, rev):
    """Commits in start..rev that start already has as cherry-picks, to leave out of the notes.

    Only when start isn't in rev's history (notes since the last stable release, made on its
    release/X.Y branch): its fixes were cherry-picked into develop too, or picked from develop
    into it. A copy is one with the same patch, or one whose 'cherry picked from' line (git
    cherry-pick -x) points into start, or the commit that a copy in start was picked from. A PR
    merge is left out too when every commit it brought is left out.
    """
    if not start or not start.startswith("v") or git("merge-base", "--is-ancestor", start, rev, check=False) is not None:
        return []
    ours = git("rev-list", "--no-merges", f"{start}..{rev}").split()
    kept = set(git("rev-list", "--no-merges", "--cherry-pick", "--right-only", f"{start}...{rev}").split())
    skip = {c for c in ours if c not in kept}

    def in_start(source):
        return git("merge-base", "--is-ancestor", source, start, check=False) is not None

    for sha, sources in cherry_picked_from(f"{start}..{rev}").items():
        if any(in_start(s) for s in sources):
            skip.add(sha)
    base = git("merge-base", start, rev)
    picked_into_start = {s for sources in cherry_picked_from(f"{base}..{start}").values() for s in sources}
    for sha in ours:
        if any(sha.startswith(s) for s in picked_into_start):
            skip.add(sha)

    for merge in git("rev-list", "--merges", f"{start}..{rev}").split():
        brought = git("rev-list", "--no-merges", f"{merge}^1..{merge}").split()
        if brought and all(c in skip for c in brought):
            skip.add(merge)
    return sorted(skip)


def next_release(channel, bump_part, version):
    branch = git("rev-parse", "--abbrev-ref", "HEAD")
    head = git("rev-parse", "HEAD")
    tags = all_tags()
    here = reachable_tags("HEAD")
    release_branch = RELEASE_BRANCH_RE.match(branch)
    # develop is ahead of every release line, but stable tags sit on release/X.Y branches, which
    # aren't merged into it: on develop the last stable release is the newest of all of them.
    stable_core, stable_tag = last_stable(here if release_branch else tags)
    out = {"branch": branch, "create_branch": ""}

    if branch != "develop" and not release_branch:
        raise ReleaseError(f"Run it on develop or a release/X.Y branch, not on '{branch}'")

    if channel == "stable":
        if not release_branch:
            raise ReleaseError("A stable release is made on its release/X.Y branch, from the last RC")
        line = tuple(int(x) for x in release_branch.groups())
        rcs = {t: p for t, p in here.items() if p[1] == "rc" and p[0][:2] == line}
        if not rcs:
            raise ReleaseError(f"No RC of {fmt(line)}.x on {branch} yet: make an RC first")
        rc_tag = max(rcs, key=lambda t: sort_key(rcs[t]))
        core = rcs[rc_tag][0]
        if version and parse_core(version, "--version") != core:
            raise ReleaseError(f"The last RC is {rc_tag}; a stable release can only promote it")
        tag = f"v{fmt(core)}"
        if tag in tags:
            raise ReleaseError(f"{tag} already exists")
        rc_sha = git("rev-list", "-n", "1", rc_tag)
        if rc_sha != head:
            ahead = git("rev-list", "--count", f"{rc_tag}..HEAD")
            raise ReleaseError(
                f"{branch} has {ahead} commit(s) after {rc_tag}. The stable release is the last "
                f"RC's build: make a new RC with them first.")
        out.update(version=fmt(core), tag=tag, sha=rc_sha, promotes=rc_tag)
    else:
        if version:
            core = parse_core(version, "--version")
        elif bump_part == "auto":
            if release_branch:
                line = tuple(int(x) for x in release_branch.groups())
                core = bump(stable_core, "patch") if stable_core and stable_core[:2] == line else line + (0,)
            else:
                planned = parse_core(Path("VERSION").read_text(), "VERSION")
                core = planned if not stable_core or planned > stable_core else bump(stable_core, commits_bump(stable_tag))
        else:
            if not stable_core:
                raise ReleaseError("There's no stable v* tag to bump yet: use bump auto or a version")
            if release_branch and bump_part != "patch":
                raise ReleaseError(f"Only patch releases are made on {branch}")
            core = bump(stable_core, bump_part)

        if release_branch and core[:2] != tuple(int(x) for x in release_branch.groups()):
            raise ReleaseError(f"{fmt(core)} doesn't belong on {branch}")
        if stable_core and core <= stable_core:
            raise ReleaseError(f"{fmt(core)} isn't higher than the last stable release {stable_tag}")
        if f"v{fmt(core)}" in tags:
            raise ReleaseError(f"v{fmt(core)} is already released")
        if channel == "beta" and any(p[0] == core and p[1] == "rc" for p in tags.values()):
            raise ReleaseError(f"{fmt(core)} already has release candidates: no more betas")

        same = [p[2] for p in tags.values() if p[0] == core and p[1] == channel]
        n = max(same, default=0) + 1
        out.update(version=f"{fmt(core)}-{channel}.{n}", tag=f"v{fmt(core)}-{channel}.{n}", sha=head)

        if channel == "rc" and not release_branch:
            name = f"release/{core[0]}.{core[1]}"
            if remote_branch_exists(name):
                raise ReleaseError(f"{name} exists: make the RC there")
            out["create_branch"] = name

    out["prerelease"] = "true" if channel != "stable" else "false"
    out["notes_from"] = notes_start(out["sha"], parse_tag(out["tag"]))
    out["notes_skip"] = " ".join(shipped_commits(out["notes_from"], out["sha"]))
    return out


def range_for(tag):
    parsed = parse_tag(tag)
    if not parsed:
        raise ReleaseError(f"'{tag}' isn't a release tag vX.Y.Z[-beta.N|-rc.N]")
    start = notes_start(tag, parsed)
    return {"tag": tag, "version": tag[1:], "prerelease": "true" if parsed[1] else "false",
            "notes_from": start, "range": f"{start}..{tag}" if start else tag,
            "notes_skip": " ".join(shipped_commits(start, tag))}


def rc_for(tag):
    parsed = parse_tag(tag)
    if not parsed or parsed[1] is not None:
        raise ReleaseError(f"'{tag}' isn't a stable release tag vX.Y.Z")
    core = parsed[0]
    rcs = {t: p for t, p in all_tags().items() if p[0] == core and p[1] == "rc"}
    if not rcs:
        raise ReleaseError(f"{tag} has no release candidate: a stable release is the last RC's build")
    last = max(rcs, key=lambda t: sort_key(rcs[t]))
    sha = git("rev-parse", f"{tag}^{{commit}}")
    if git("rev-parse", f"{last}^{{commit}}") != sha:
        raise ReleaseError(f"{tag} isn't on the commit of the last RC, {last}: tag that commit instead")
    return {"tag": tag, "rc_tag": last}


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--channel", choices=["beta", "rc", "stable"])
    ap.add_argument("--bump", choices=["auto", "patch", "minor", "major"], default="auto")
    ap.add_argument("--version", default="")
    ap.add_argument("--range-for", metavar="TAG")
    ap.add_argument("--rc-for", metavar="TAG")
    args = ap.parse_args()
    try:
        if args.range_for:
            out = range_for(args.range_for)
        elif args.rc_for:
            out = rc_for(args.rc_for)
        elif args.channel:
            out = next_release(args.channel, args.bump, args.version.strip())
        else:
            ap.error("--channel, --range-for or --rc-for is needed")
    except ReleaseError as e:
        # GitHub Actions reads the ::error:: annotation from stdout.
        print(f"::error::{e}", file=sys.stdout if os.environ.get("GITHUB_ACTIONS") else sys.stderr)
        return 1
    for k, v in out.items():
        print(f"{k}={v}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
