#!/usr/bin/env python3
"""Tests for SPDX package-license inventory generation and validation."""

from __future__ import annotations

import importlib.util
import json
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[1] / ".github/scripts/license_inventory.py"
SPEC = importlib.util.spec_from_file_location("nexa_license_inventory", SCRIPT)
assert SPEC is not None and SPEC.loader is not None
MODULE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MODULE)


def sbom() -> dict:
    return {
        "spdxVersion": "SPDX-2.3",
        "documentNamespace": "https://spdx.org/spdxdocs/nexa-license-test",
        "packages": [
            {
                "SPDXID": "SPDXRef-Package-Zlib",
                "name": "zlib",
                "versionInfo": "1.3.1",
                "licenseDeclared": "Zlib",
                "licenseConcluded": "Zlib",
                "downloadLocation": "NOASSERTION",
                "supplier": "NOASSERTION",
            },
            {
                "SPDXID": "SPDXRef-Package-Unknown",
                "name": "sample-runtime",
                "versionInfo": "2.0",
                "licenseDeclared": "NOASSERTION",
                "licenseConcluded": "NOASSERTION",
            },
        ],
    }


class LicenseInventoryTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.sbom_path = self.root / "sbom.spdx.json"
        self.inventory_path = self.root / "licenses.json"

    def tearDown(self) -> None:
        self.temp.cleanup()

    def write_sbom(self, value: dict) -> None:
        self.sbom_path.write_text(json.dumps(value), encoding="utf-8")

    def test_generates_sorted_license_inventory(self) -> None:
        self.write_sbom(sbom())
        inventory = MODULE.build_inventory(self.sbom_path)
        self.inventory_path.write_text(json.dumps(inventory), encoding="utf-8")
        summary = MODULE.validate_inventory(self.inventory_path, 2)
        self.assertEqual(summary["packages"], 2)
        self.assertEqual(summary["distinctDeclaredLicenses"], 2)
        self.assertEqual(summary["packagesWithoutDeclaredLicense"], 1)
        self.assertEqual(inventory["packages"][0]["name"], "sample-runtime")

    def test_missing_license_fields_are_explicitly_noassertion(self) -> None:
        data = sbom()
        data["packages"][1].pop("licenseDeclared")
        self.write_sbom(data)
        inventory = MODULE.build_inventory(self.sbom_path)
        row = next(item for item in inventory["packages"] if item["name"] == "sample-runtime")
        self.assertEqual(row["licenseDeclared"], "NOASSERTION")

    def test_duplicate_spdx_package_ids_are_rejected(self) -> None:
        data = sbom()
        data["packages"][1]["SPDXID"] = data["packages"][0]["SPDXID"]
        self.write_sbom(data)
        with self.assertRaisesRegex(ValueError, "Duplicate SPDX package"):
            MODULE.build_inventory(self.sbom_path)

    def test_inventory_summary_tampering_is_rejected(self) -> None:
        self.write_sbom(sbom())
        inventory = MODULE.build_inventory(self.sbom_path)
        inventory["packagesWithoutDeclaredLicense"] = 0
        self.inventory_path.write_text(json.dumps(inventory), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "packagesWithoutDeclaredLicense"):
            MODULE.validate_inventory(self.inventory_path)

    def test_inventory_package_count_must_match_source_sbom(self) -> None:
        self.write_sbom(sbom())
        inventory = MODULE.build_inventory(self.sbom_path)
        self.inventory_path.write_text(json.dumps(inventory), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "does not match source SBOM"):
            MODULE.validate_inventory(self.inventory_path, 3)


if __name__ == "__main__":
    unittest.main(verbosity=2)
