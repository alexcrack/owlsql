# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/next-release.py (specs/releases.md §3) in throwaway git repositories.

    python3 -m unittest discover -s tests/tools        (ctest: test_next_release)
"""
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[2] / "tools" / "next-release.py"


class Repo:
    """A repository with an origin, on develop, with VERSION 0.9.0."""

    def __init__(self, root):
        self.path = Path(root) / "work"
        origin = Path(root) / "origin.git"
        subprocess.run(["git", "init", "-q", "--bare", "-b", "develop", str(origin)], check=True)
        subprocess.run(["git", "init", "-q", "-b", "develop", str(self.path)], check=True)
        self.git("config", "user.name", "Test")
        self.git("config", "user.email", "test@example.invalid")
        self.git("config", "commit.gpgsign", "false")
        self.git("config", "tag.gpgsign", "false")
        self.git("remote", "add", "origin", str(origin))
        (self.path / "VERSION").write_text("0.9.0\n")
        self.git("add", "VERSION")
        self.git("commit", "-q", "-m", "chore: start")
        self.counter = 0

    def git(self, *args):
        return subprocess.run(["git", *args], cwd=self.path, check=True, capture_output=True,
                              text=True).stdout.strip()

    def commit(self, message):
        self.counter += 1
        (self.path / f"f{self.counter}").write_text(message)
        self.git("add", ".")
        self.git("commit", "-q", "-m", message)
        return self.git("rev-parse", "HEAD")

    def tag(self, tag, rev="HEAD"):
        self.git("tag", "-a", tag, rev, "-m", tag)

    def run(self, *args):
        """(exit code, {key: value}, stderr)."""
        env = {k: v for k, v in os.environ.items() if k != "GITHUB_ACTIONS"}
        result = subprocess.run([sys.executable, str(SCRIPT), *args], cwd=self.path,
                                capture_output=True, text=True, env=env)
        out = dict(line.split("=", 1) for line in result.stdout.splitlines() if "=" in line)
        return result.returncode, out, result.stderr

    def ok(self, *args):
        code, out, err = self.run(*args)
        if code != 0:
            raise AssertionError(f"next-release.py {' '.join(args)} failed: {err}")
        return out

    def error(self, *args):
        code, _, err = self.run(*args)
        if code == 0:
            raise AssertionError(f"next-release.py {' '.join(args)} should have failed")
        return err


class NextReleaseTest(unittest.TestCase):
    def setUp(self):
        # Git makes its objects read-only, which Windows refuses to delete.
        self.tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.repo = Repo(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def test_first_beta_from_version_file(self):
        self.repo.commit("feat: something")
        out = self.repo.ok("--channel", "beta")
        self.assertEqual(out["tag"], "v0.9.0-beta.1")
        self.assertEqual(out["version"], "0.9.0-beta.1")
        self.assertEqual(out["prerelease"], "true")
        self.assertEqual(out["notes_from"], "")
        self.assertEqual(out["create_branch"], "")

    def test_betas_count_up_and_notes_start_at_the_previous_tag(self):
        self.repo.tag("v0.9.0-beta.1")
        self.repo.commit("fix: something")
        out = self.repo.ok("--channel", "beta")
        self.assertEqual(out["tag"], "v0.9.0-beta.2")
        self.assertEqual(out["notes_from"], "v0.9.0-beta.1")

    def test_explicit_version_and_bump_without_stable_tag(self):
        self.assertEqual(self.repo.ok("--channel", "beta", "--version", "1.0.0")["tag"],
                         "v1.0.0-beta.1")
        self.assertIn("no stable", self.repo.error("--channel", "beta", "--bump", "minor"))
        self.assertIn("MAJOR.MINOR.PATCH",
                      self.repo.error("--channel", "beta", "--version", "1.0"))

    def test_only_develop_and_release_branches(self):
        self.repo.git("checkout", "-q", "-b", "feat/x")
        self.assertIn("develop or a release/X.Y", self.repo.error("--channel", "beta"))

    def test_first_rc_on_develop_creates_the_release_branch(self):
        self.repo.tag("v0.9.0-beta.1")
        self.repo.commit("feat: more")
        out = self.repo.ok("--channel", "rc")
        self.assertEqual(out["tag"], "v0.9.0-rc.1")
        self.assertEqual(out["create_branch"], "release/0.9")

    def test_no_rc_on_develop_once_the_release_branch_exists(self):
        self.repo.git("push", "-q", "origin", "HEAD:refs/heads/release/0.9")
        self.assertIn("make the RC there", self.repo.error("--channel", "rc"))

    def test_no_beta_after_an_rc(self):
        self.repo.tag("v0.9.0-rc.1")
        self.repo.commit("fix: late")
        self.assertIn("no more betas", self.repo.error("--channel", "beta"))

    def test_stable_promotes_the_last_rc_on_its_commit(self):
        self.repo.tag("v0.9.0-rc.1")
        self.repo.git("checkout", "-q", "-b", "release/0.9")
        self.repo.commit("fix: in the rc")
        self.repo.tag("v0.9.0-rc.2")
        out = self.repo.ok("--channel", "stable")
        self.assertEqual(out["tag"], "v0.9.0")
        self.assertEqual(out["promotes"], "v0.9.0-rc.2")
        self.assertEqual(out["prerelease"], "false")
        self.assertEqual(out["sha"], self.repo.git("rev-parse", "HEAD"))
        self.assertEqual(out["notes_from"], "")
        self.repo.tag("v0.9.0")
        self.assertEqual(self.repo.ok("--rc-for", "v0.9.0")["rc_tag"], "v0.9.0-rc.2")

    def test_stable_refused_after_commits_past_the_rc_and_on_develop(self):
        self.assertIn("release/X.Y branch", self.repo.error("--channel", "stable"))
        self.repo.git("checkout", "-q", "-b", "release/0.9")
        self.assertIn("make an RC first", self.repo.error("--channel", "stable"))
        self.repo.tag("v0.9.0-rc.1")
        self.repo.commit("fix: after the rc")
        self.assertIn("make a new RC", self.repo.error("--channel", "stable"))

    def test_rc_for_refuses_a_stable_tag_off_the_rc(self):
        self.repo.tag("v0.9.0-rc.1")
        self.repo.commit("fix: after")
        self.repo.tag("v0.9.0")
        self.assertIn("last RC", self.repo.error("--rc-for", "v0.9.0"))
        self.assertIn("no release candidate", self.repo.error("--rc-for", "v1.0.0"))

    def test_after_a_stable_release(self):
        self.repo.tag("v0.9.0-rc.1")
        self.repo.git("checkout", "-q", "-b", "release/0.9")
        self.repo.tag("v0.9.0")
        # release/0.9: the next patch.
        self.repo.commit("fix: on the release branch")
        self.assertEqual(self.repo.ok("--channel", "rc")["tag"], "v0.9.1-rc.1")
        self.assertIn("Only patch", self.repo.error("--channel", "rc", "--bump", "minor"))
        self.assertIn("doesn't belong",
                      self.repo.error("--channel", "rc", "--version", "0.10.0"))
        # develop, VERSION not higher than 0.9.0: by the commit types.
        self.repo.git("checkout", "-q", "develop")
        self.repo.commit("fix: on develop")
        out = self.repo.ok("--channel", "beta")
        self.assertEqual(out["tag"], "v0.9.1-beta.1")
        self.assertEqual(out["notes_from"], "v0.9.0")
        self.repo.commit("feat: new")
        self.assertEqual(self.repo.ok("--channel", "beta")["tag"], "v0.10.0-beta.1")
        self.repo.commit("feat!: breaking")
        self.assertEqual(self.repo.ok("--channel", "beta")["tag"], "v1.0.0-beta.1")
        self.assertEqual(self.repo.ok("--channel", "beta", "--bump", "patch")["tag"],
                         "v0.9.1-beta.1")
        self.assertIn("isn't higher",
                      self.repo.error("--channel", "beta", "--version", "0.9.0"))
        # A higher VERSION wins.
        (self.repo.path / "VERSION").write_text("2.0.0\n")
        self.assertEqual(self.repo.ok("--channel", "beta")["tag"], "v2.0.0-beta.1")

    def test_range_for(self):
        self.repo.tag("v0.9.0-beta.1")
        self.repo.commit("feat: a")
        self.repo.tag("v0.9.0-beta.2")
        out = self.repo.ok("--range-for", "v0.9.0-beta.2")
        self.assertEqual(out["range"], "v0.9.0-beta.1..v0.9.0-beta.2")
        self.assertEqual(out["prerelease"], "true")
        self.assertEqual(self.repo.ok("--range-for", "v0.9.0-beta.1")["range"], "v0.9.0-beta.1")
        self.assertIn("isn't a release tag", self.repo.error("--range-for", "nope"))

    def test_notes_leave_out_what_the_last_stable_release_has_as_cherry_picks(self):
        # 0.9.0 from release/0.9 with a fix cherry-picked from develop; then 0.10.0 from develop:
        # its notes start at v0.9.0, which isn't in its history, and leave the fix out.
        self.repo.tag("v0.9.0-rc.1")
        fix = self.repo.commit("fix: shipped in 0.9.0")
        self.repo.git("checkout", "-q", "-b", "release/0.9", "v0.9.0-rc.1")
        self.repo.git("cherry-pick", "-x", fix)
        self.repo.tag("v0.9.0-rc.2")
        self.repo.tag("v0.9.0")
        self.repo.git("checkout", "-q", "develop")
        new = self.repo.commit("feat: after 0.9.0")
        self.repo.tag("v0.10.0-rc.1")
        self.repo.git("checkout", "-q", "-b", "release/0.10")
        out = self.repo.ok("--channel", "stable")
        self.assertEqual(out["tag"], "v0.10.0")
        self.assertEqual(out["notes_from"], "v0.9.0")
        skipped = out["notes_skip"].split()
        self.assertIn(fix, skipped)
        self.assertNotIn(new, skipped)
        # develop after 0.10's first RC: no more 0.10.0 betas; with VERSION raised, 0.11.0, whose
        # notes start at the previous tag in its history.
        self.repo.git("checkout", "-q", "develop")
        self.repo.commit("feat: later")
        self.assertIn("no more betas", self.repo.error("--channel", "beta"))
        (self.repo.path / "VERSION").write_text("0.11.0\n")
        self.repo.commit("chore: 0.11.0")
        out = self.repo.ok("--channel", "beta")
        self.assertEqual(out["tag"], "v0.11.0-beta.1")
        self.assertEqual(out["notes_from"], "v0.10.0-rc.1")

if __name__ == "__main__":
    unittest.main()
