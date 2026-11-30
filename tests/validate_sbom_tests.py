#!/usr/bin/env python3
"""Unit tests for SPDX SBOM structural validation."""

from __future__ import annotations

import json
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPTS = Path(__file__).resolve().parents[1] / ".github/scripts"
sys.path.insert(0, str(SCRIPTS))
from validate_sbom import validate_spdx  # noqa: E402


def valid_document() -> dict:
    return {
        "spdxVersion": "SPDX-2.3",
        "dataLicense": "CC0-1.0",
        "SPDXID": "SPDXRef-DOCUMENT",
        "name": "Nexa Machine",
        "documentNamespace": "https://spdx.org/spdxdocs/nexa-machine-test",
        "creationInfo": {
            "creators": ["Tool: syft-test"],
            "created": "2026-11-30T00:00:00Z",
        },
        "packages": [
            {
                "name": "Qt",
                "SPDXID": "SPDXRef-Package-Qt",
            }
        ],
        "files": [
            {
                "fileName": "src/main.cpp",
                "SPDXID": "SPDXRef-File-main",
            }
        ],
        "relationships": [
            {
                "spdxElementId": "SPDXRef-DOCUMENT",
                "relationshipType": "DESCRIBES",
                "relatedSpdxElement": "SPDXRef-Package-Qt",
            }
        ],
    }


class SpdxValidationTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.path = Path(self.temp.name) / "sbom.spdx.json"

    def tearDown(self) -> None:
        self.temp.cleanup()

    def write(self, value: dict) -> None:
        self.path.write_text(json.dumps(value), encoding="utf-8")

    def test_valid_spdx_document_reports_inventory(self) -> None:
        self.write(valid_document())
        summary = validate_spdx(self.path)
        self.assertEqual(summary["spdxVersion"], "SPDX-2.3")
        self.assertEqual(summary["packages"], 1)
        self.assertEqual(summary["files"], 1)
        self.assertEqual(summary["relationships"], 1)

    def test_rejects_unsupported_spdx_version(self) -> None:
        document = valid_document()
        document["spdxVersion"] = "SPDX-3.0"
        self.write(document)
        with self.assertRaisesRegex(ValueError, "SPDX version"):
            validate_spdx(self.path)

    def test_rejects_duplicate_spdx_identifiers(self) -> None:
        document = valid_document()
        document["files"][0]["SPDXID"] = "SPDXRef-Package-Qt"
        self.write(document)
        with self.assertRaisesRegex(ValueError, "Duplicate SPDX identifier"):
            validate_spdx(self.path)

    def test_rejects_incomplete_relationships(self) -> None:
        document = valid_document()
        document["relationships"][0].pop("relatedSpdxElement")
        self.write(document)
        with self.assertRaisesRegex(ValueError, "relatedSpdxElement"):
            validate_spdx(self.path)

    def test_rejects_missing_creation_metadata(self) -> None:
        document = valid_document()
        document.pop("creationInfo")
        self.write(document)
        with self.assertRaisesRegex(ValueError, "creationInfo.creators"):
            validate_spdx(self.path)


if __name__ == "__main__":
    unittest.main(verbosity=2)
