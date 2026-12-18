#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>
# SPDX-License-Identifier: Apache-2.0
"""Verify that source files contain SPDX license headers."""

from __future__ import annotations

import pathlib
import sys

COPYRIGHT = "SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me>"
LICENSE = "SPDX-License-Identifier: Apache-2.0"

EXCLUDED_DIRS = {
    ".git",
    "build",
    "out",
    "cmake-build-debug",
    "cmake-build-release",
    "_deps",
    ".cache",
}
SOURCE_SUFFIXES = {".hpp", ".h", ".cpp", ".cc", ".cxx", ".py"}


def comment_style(path: pathlib.Path) -> str | None:
    suffix = path.suffix.lower()
    if suffix in {".hpp", ".h", ".cpp", ".cc", ".cxx"}:
        return "//"
    if suffix == ".py":
        return "#"
    return None


def header_lines(style: str) -> list[str]:
    if style == "//":
        return [f"// {COPYRIGHT}", f"// {LICENSE}"]
    return [f"# {COPYRIGHT}", f"# {LICENSE}"]


def check_file(path: pathlib.Path, root: pathlib.Path) -> bool:
    relative = path.relative_to(root).as_posix()
    if path.suffix.lower() not in SOURCE_SUFFIXES:
        return True

    style = comment_style(path)
    if style is None:
        return True

    try:
        lines = path.read_text(encoding="utf-8").splitlines()
    except (OSError, UnicodeDecodeError) as error:
        print(f"error: could not read {relative}: {error}", file=sys.stderr)
        return False

    start = 0
    if lines and lines[0].startswith("#!"):
        start = 1

    expected = header_lines(style)
    if lines[start : start + len(expected)] == expected:
        return True

    print(f"missing SPDX header: {relative}", file=sys.stderr)
    print(f"  expected: {expected[0]}", file=sys.stderr)
    print(f"  expected: {expected[1]}", file=sys.stderr)
    return False


def main() -> int:
    root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else ".").resolve()
    ok = True

    for path in sorted(root.rglob("*")):
        if not path.is_file():
            continue
        if any(part in EXCLUDED_DIRS for part in path.relative_to(root).parts):
            continue
        if not check_file(path, root):
            ok = False

    if ok:
        print("All source files have valid SPDX headers.")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
