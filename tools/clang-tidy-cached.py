#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Runs clang-tidy on many files in parallel and skips the ones that passed before.

A file is skipped when its key — a hash of the preprocessed translation unit (comments kept,
so NOLINT changes count), its compile command, .clang-tidy and the clang-tidy version — is in
the cache directory. Only passing files are cached: a file with findings runs again every
time. Entries not used by the run are removed, so the directory holds exactly the current tree's
passes and can be saved as a CI cache as is.

  tools/clang-tidy-cached.py -p build/ci --cache-dir .clang-tidy-cache $(git ls-files '*.cpp')
"""

import argparse
import concurrent.futures
import hashlib
import json
import os
import shlex
import subprocess
import sys
import time
from pathlib import Path


def compile_commands(build_dir: Path) -> dict:
    entries = json.loads((build_dir / "compile_commands.json").read_text())
    commands = {}
    for entry in entries:
        file = Path(entry["directory"], entry["file"]).resolve()
        args = entry.get("arguments") or shlex.split(entry["command"])
        commands[file] = (entry["directory"], args)
    return commands


def preprocess_args(args: list) -> list:
    """The compile command turned into "preprocess to stdout, keep comments"."""
    out = []
    skip = False
    for arg in args:
        if skip:
            skip = False
            continue
        if arg == "-o":
            skip = True
            continue
        if arg == "-c" or arg.startswith("-o"):
            continue
        out.append(arg)
    return out[:1] + ["-E", "-C"] + out[1:]


def tidy_key(base: bytes, directory: str, args: list) -> str:
    preprocessed = subprocess.run(preprocess_args(args), cwd=directory, capture_output=True,
                                  check=True).stdout
    digest = hashlib.sha256(base)
    digest.update("\0".join(args).encode())
    digest.update(preprocessed)
    return digest.hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("-p", dest="build_dir", required=True, type=Path,
                        help="directory with compile_commands.json")
    parser.add_argument("--cache-dir", required=True, type=Path)
    parser.add_argument("-j", "--jobs", type=int, default=os.cpu_count())
    parser.add_argument("--clang-tidy", default="clang-tidy")
    parser.add_argument("files", nargs="+", type=Path)
    options = parser.parse_args()

    commands = compile_commands(options.build_dir)
    version = subprocess.run([options.clang_tidy, "--version"], capture_output=True, text=True,
                             check=True).stdout
    base = (version + Path(".clang-tidy").read_text()).encode()
    options.cache_dir.mkdir(parents=True, exist_ok=True)

    def check(file: Path):
        entry = commands.get(file.resolve())
        if entry is None:
            return file, "missing", f"{file}: not in compile_commands.json\n", None
        key = tidy_key(base, *entry)
        if (options.cache_dir / key).exists():
            return file, "cached", "", key
        result = subprocess.run([options.clang_tidy, "-p", str(options.build_dir), "--quiet",
                                 "--warnings-as-errors=*", str(file)],
                                capture_output=True, text=True)
        if result.returncode != 0:
            return file, "failed", result.stdout + result.stderr, None
        (options.cache_dir / key).touch()
        return file, "passed", "", key

    started = time.monotonic()
    counts = {"cached": 0, "passed": 0, "failed": 0, "missing": 0}
    used = set()
    with concurrent.futures.ThreadPoolExecutor(max_workers=options.jobs) as pool:
        for file, status, output, key in pool.map(check, options.files):
            counts[status] += 1
            if key:
                used.add(key)
            if status in ("failed", "missing"):
                print(f"== {file}\n{output.rstrip()}", flush=True)
            elif status == "passed":
                print(f"ok      {file}", flush=True)

    for entry in options.cache_dir.iterdir():
        if entry.name not in used:
            entry.unlink()

    print(f"clang-tidy: {counts['passed']} checked, {counts['cached']} cached, "
          f"{counts['failed']} failed, {counts['missing']} without a compile command "
          f"({time.monotonic() - started:.0f} s)")
    return 1 if counts["failed"] or counts["missing"] else 0


if __name__ == "__main__":
    sys.exit(main())
