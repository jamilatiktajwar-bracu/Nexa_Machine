#!/usr/bin/env python3
"""Regression tests for Grype vulnerability report validation."""

from __future__ import annotations

import json
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPTS = Path(__file__).resolve().parents[1] / ".github/scripts"
sys.path.insert(0, str(SCRIPTS))
from grype_validation import validate_grype_report  # noqa: E402


def report() -> dict:
    return {
        "matches": [
            {
                "vulnerability": {"id": "CVE-2026-12345", "severity": "High"},
                "artifact": {"name": "example-lib", "version": "1.2.3"},
            }
        ],
        "ignoredMatches": [],
        "descriptor": {"name": "grype", "version": "0.0.0-test"},
    }


class GrypeValidationTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.path = Path(self.temp.name) / "grype.json"

    def tearDown(self) -> None:
        self.temp.cleanup()

    def write(self, payload: dict) -> None:
        self.path.write_text(json.dumps(payload), encoding="utf-8")

    def test_valid_report_counts_findings(self) -> None:
        self.write(report())
        result = validate_grype_report(self.path)
        self.assertEqual(result["matches"], 1)
        self.assertEqual(result["high"], 1)
        self.assertEqual(result["critical"], 0)

    def test_empty_vulnerability_result_is_valid(self) -> None:
        payload = report()
        payload["matches"] = []
        self.write(payload)
        self.assertEqual(validate_grype_report(self.path)["matches"], 0)

    def test_missing_matches_array_is_rejected(self) -> None:
        self.write({"ignoredMatches": []})
        with self.assertRaisesRegex(ValueError, "matches"):
            validate_grype_report(self.path)

    def test_malformed_match_is_rejected(self) -> None:
        payload = report()
        payload["matches"][0].pop("artifact")
        self.write(payload)
        with self.assertRaisesRegex(ValueError, "artifact data"):
            validate_grype_report(self.path)

    def test_unknown_severity_is_counted_as_unknown(self) -> None:
        payload = report()
        payload["matches"][0]["vulnerability"]["severity"] = "Unknown"
        self.write(payload)
        self.assertEqual(validate_grype_report(self.path)["matches"], 1)


if __name__ == "__main__":
    unittest.main(verbosity=2)
