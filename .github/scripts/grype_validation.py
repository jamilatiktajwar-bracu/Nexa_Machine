#!/usr/bin/env python3
"""Validate Grype JSON vulnerability scan reports."""

from __future__ import annotations

import json
from pathlib import Path
from typing import Any


SEVERITIES = {"negligible", "low", "medium", "high", "critical", "unknown"}


def validate_grype_report(path: Path) -> dict[str, int]:
    try:
        report: Any = json.loads(path.read_text(encoding="utf-8-sig"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ValueError(f"Cannot read Grype JSON report {path}: {exc}") from exc
    if not isinstance(report, dict):
        raise ValueError("Grype report root must be a JSON object")

    matches = report.get("matches")
    ignored = report.get("ignoredMatches", [])
    if not isinstance(matches, list) or not isinstance(ignored, list):
        raise ValueError("Grype report must contain matches and ignoredMatches arrays")

    counts = {severity: 0 for severity in SEVERITIES}
    for index, match in enumerate(matches):
        if not isinstance(match, dict):
            raise ValueError(f"Grype match {index} must be an object")
        vulnerability = match.get("vulnerability")
        artifact = match.get("artifact")
        if not isinstance(vulnerability, dict) or not isinstance(artifact, dict):
            raise ValueError(f"Grype match {index} is missing vulnerability or artifact data")
        if not isinstance(vulnerability.get("id"), str) or not vulnerability["id"].strip():
            raise ValueError(f"Grype match {index} has no vulnerability ID")
        if not isinstance(artifact.get("name"), str) or not artifact["name"].strip():
            raise ValueError(f"Grype match {index} has no affected artifact name")
        severity = vulnerability.get("severity", "unknown")
        if not isinstance(severity, str) or severity.lower() not in SEVERITIES:
            raise ValueError(f"Grype match {index} has an unsupported severity")
        counts[severity.lower()] += 1

    if any(not isinstance(item, dict) for item in ignored):
        raise ValueError("Grype ignoredMatches entries must be objects")
    return {
        "matches": len(matches),
        "ignored": len(ignored),
        "high": counts["high"],
        "critical": counts["critical"],
    }


def main() -> int:
    import argparse
    import sys

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("report", type=Path)
    args = parser.parse_args()
    try:
        counts = validate_grype_report(args.report)
    except ValueError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    print(
        "PASS: Grype report structure; "
        f"matches={counts['matches']}, ignored={counts['ignored']}, "
        f"high={counts['high']}, critical={counts['critical']}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
