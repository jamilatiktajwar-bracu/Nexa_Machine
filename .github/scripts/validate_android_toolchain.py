#!/usr/bin/env python3
"""Fail CI when the pinned Android Gradle Plugin exceeds the CI Gradle baseline."""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ANDROID_BUILD = ROOT / "mobile/android/build.gradle.kts"
CI_WORKFLOW = ROOT / ".github/workflows/ci.yml"

# Minimum Gradle versions from the Android Gradle Plugin compatibility table.
# Keep this map current when deliberately upgrading the Android build toolchain.
MIN_GRADLE_BY_AGP = {
    (8, 7): (8, 9, 0),
    (8, 8): (8, 10, 2),
    (8, 9): (8, 11, 1),
    (8, 10): (8, 11, 1),
    (8, 11): (8, 13, 0),
    (8, 12): (8, 13, 0),
    (8, 13): (8, 13, 0),
    (9, 0): (9, 1, 0),
    (9, 1): (9, 3, 1),
    (9, 2): (9, 4, 1),
    (9, 3): (9, 5, 0),
    (9, 4): (9, 6, 0),
    (9, 5): (9, 6, 0),
}


def version_tuple(value: str) -> tuple[int, int, int]:
    parts = [int(part) for part in value.split(".")]
    return tuple((parts + [0, 0, 0])[:3])


def main() -> int:
    android_text = ANDROID_BUILD.read_text(encoding="utf-8")
    workflow_text = CI_WORKFLOW.read_text(encoding="utf-8")

    agp_match = re.search(
        r'id\("com\\.android\\.application"\)\\s+version\\s+"(\\d+\\.\\d+\\.\\d+)"',
        android_text,
    )
    if not agp_match:
        print(f"Could not find the Android Gradle Plugin version in {ANDROID_BUILD}", file=sys.stderr)
        return 1

    gradle_versions = set(
        re.findall(r"gradle-(\\d+\\.\\d+(?:\\.\\d+)?)-bin\\.zip", workflow_text)
    )
    if len(gradle_versions) != 1:
        print(
            "Expected one consistent pinned Gradle distribution across CI Android jobs; "
            f"found {sorted(gradle_versions)}",
            file=sys.stderr,
        )
        return 1

    agp_version = version_tuple(agp_match.group(1))
    gradle_version = version_tuple(next(iter(gradle_versions)))
    minimum = MIN_GRADLE_BY_AGP.get(agp_version[:2])
    if minimum is None:
        print(
            f"No Gradle compatibility entry for AGP {agp_match.group(1)}; "
            "update MIN_GRADLE_BY_AGP as part of the toolchain migration.",
            file=sys.stderr,
        )
        return 1

    if gradle_version < minimum:
        minimum_text = ".".join(str(part) for part in minimum)
        actual_text = ".".join(str(part) for part in gradle_version)
        print(
            f"Incompatible Android build toolchain: AGP {agp_match.group(1)} "
            f"requires Gradle {minimum_text} or newer, but CI pins Gradle {actual_text}.",
            file=sys.stderr,
        )
        return 1

    print(
        f"Android build toolchain is compatible: AGP {agp_match.group(1)}, "
        f"Gradle {'.'.join(str(part) for part in gradle_version)}."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
