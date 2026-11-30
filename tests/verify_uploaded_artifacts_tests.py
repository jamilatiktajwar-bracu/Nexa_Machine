#!/usr/bin/env python3
"""Regression tests for post-upload Nexa artifact verification."""

from __future__ import annotations

import hashlib
import importlib.util
import io
import json
import tempfile
import unittest
import zipfile
import tarfile
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[1] / ".github/scripts/verify-uploaded-artifacts.py"
SPEC = importlib.util.spec_from_file_location("nexa_artifact_verifier", SCRIPT)
assert SPEC is not None and SPEC.loader is not None
VERIFIER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(VERIFIER)

COMMIT = "a" * 40


def write_zip(path: Path, members: dict[str, bytes]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        for name, payload in members.items():
            archive.writestr(name, payload)


def write_tar(path: Path) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with tarfile.open(path, "w:gz") as archive:
        for name in ("bin/nexa", "bin/nexa_gui"):
            payload = (name + "\n").encode()
            item = tarfile.TarInfo(name)
            item.size = len(payload)
            archive.addfile(item, io.BytesIO(payload))


def write_manifest(directory: Path, names: list[str]) -> None:
    rows = []
    for name in names:
        digest = hashlib.sha256((directory / name).read_bytes()).hexdigest()
        rows.append(f"{digest}  {name}")
    (directory / "SHA256SUMS").write_text("\n".join(rows) + "\n", encoding="utf-8")


class UploadedArtifactVerifierTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name) / "artifacts"
        self.root.mkdir()
        self._make_desktop("desktop-linux", "Linux", ["NexaMachine-Linux.tar.gz"])
        self._make_desktop(
            "desktop-windows", "Windows", ["NexaMachine-Windows.zip"]
        )
        self._make_desktop(
            "desktop-macos",
            "macOS",
            ["NexaMachine-macOS.tar.gz", "NexaMachine.app.zip"],
        )
        self._make_mobile()
        self._make_sbom()

    def tearDown(self) -> None:
        self.temp.cleanup()

    def _make_desktop(self, folder: str, platform: str, archives: list[str]) -> None:
        directory = self.root / folder
        directory.mkdir()
        for filename in archives:
            path = directory / filename
            if filename.endswith(".tar.gz"):
                write_tar(path)
            elif filename.endswith(".app.zip"):
                write_zip(
                    path,
                    {
                        "NexaMachine.app/Contents/Info.plist": b"plist",
                        "NexaMachine.app/Contents/MacOS/NexaMachine": b"binary",
                    },
                )
            else:
                write_zip(
                    path,
                    {
                        "package/bin/nexa.exe": b"cli",
                        "package/bin/nexa_gui.exe": b"gui",
                    },
                )
        (directory / "BUILDINFO.txt").write_text(
            f"NexaMachine\nCommit: {COMMIT}\nPlatform: {platform}\n",
            encoding="utf-8",
        )
        write_manifest(directory, archives)

    def _make_mobile(self) -> None:
        android = self.root / "android-debug"
        android.mkdir()
        write_zip(android / "app-debug.apk", {"AndroidManifest.xml": b"manifest"})
        write_manifest(android, ["app-debug.apk"])

        ios = self.root / "ios-simulator"
        ios.mkdir()
        write_zip(
            ios / "nexa-ios-simulator.zip",
            {"NexaMachine.app/Info.plist": b"plist"},
        )
        (ios / "NexaMachineUITests.xcresult").mkdir()
        write_manifest(ios, ["nexa-ios-simulator.zip"])

    def _make_sbom(self) -> None:
        directory = self.root / "source-sbom"
        directory.mkdir()
        document = {
            "spdxVersion": "SPDX-2.3",
            "dataLicense": "CC0-1.0",
            "SPDXID": "SPDXRef-DOCUMENT",
            "name": "Nexa Machine",
            "documentNamespace": "https://spdx.org/spdxdocs/nexa-test",
            "creationInfo": {"creators": ["Tool: syft-test"], "created": "2026-11-30T00:00:00Z"},
            "packages": [{"name": "Qt", "SPDXID": "SPDXRef-Package-Qt"}],
            "files": [{"fileName": "src/main.cpp", "SPDXID": "SPDXRef-File-main"}],
            "relationships": [{
                "spdxElementId": "SPDXRef-DOCUMENT",
                "relationshipType": "DESCRIBES",
                "relatedSpdxElement": "SPDXRef-Package-Qt",
            }],
        }
        (directory / "NexaMachine.spdx.json").write_text(json.dumps(document), encoding="utf-8")
        grype = {
            "matches": [{
                "vulnerability": {"id": "CVE-2026-12345", "severity": "High"},
                "artifact": {"name": "example-lib", "version": "1.2.3"},
            }],
            "ignoredMatches": [],
        }
        (directory / "NexaMachine.grype.json").write_text(json.dumps(grype), encoding="utf-8")
        license_inventory = {
            "schema": "nexa-license-inventory-1",
            "spdxVersion": "SPDX-2.3",
            "documentNamespace": "https://spdx.org/spdxdocs/nexa-test",
            "packageCount": 1,
            "packagesWithoutDeclaredLicense": 1,
            "declaredLicenseCounts": {"NOASSERTION": 1},
            "packages": [{
                "SPDXID": "SPDXRef-Package-Qt",
                "name": "Qt",
                "versionInfo": "NOASSERTION",
                "supplier": "NOASSERTION",
                "downloadLocation": "NOASSERTION",
                "licenseDeclared": "NOASSERTION",
                "licenseConcluded": "NOASSERTION",
            }],
        }
        (directory / "NexaMachine.licenses.json").write_text(json.dumps(license_inventory), encoding="utf-8")
        write_manifest(directory, ["NexaMachine.spdx.json", "NexaMachine.grype.json", "NexaMachine.licenses.json"])

    def test_all_uploaded_artifact_types_pass(self) -> None:
        completed = VERIFIER.verify_tree(self.root, COMMIT)
        self.assertEqual(len(completed), 8)

    def test_corrupted_downloaded_apk_is_rejected(self) -> None:
        apk = self.root / "android-debug" / "app-debug.apk"
        apk.write_bytes(apk.read_bytes() + b"tampered")
        with self.assertRaisesRegex(VERIFIER.IntegrityError, "SHA-256 mismatch"):
            VERIFIER.verify_android(apk.parent)

    def test_mac_bundle_must_be_in_checksum_manifest(self) -> None:
        directory = self.root / "desktop-macos"
        write_manifest(directory, ["NexaMachine-macOS.tar.gz"])
        with self.assertRaisesRegex(VERIFIER.IntegrityError, "coverage mismatch"):
            VERIFIER.verify_desktop(directory, "macOS", COMMIT)

    def test_wrong_build_commit_is_rejected(self) -> None:
        with self.assertRaisesRegex(VERIFIER.IntegrityError, "different commit"):
            VERIFIER.verify_tree(self.root, "b" * 40)

    def test_missing_ios_test_evidence_is_rejected(self) -> None:
        (self.root / "ios-simulator" / "NexaMachineUITests.xcresult").rmdir()
        with self.assertRaisesRegex(VERIFIER.IntegrityError, "xcresult"):
            VERIFIER.verify_ios(self.root / "ios-simulator")

    def test_corrupted_sbom_download_is_rejected(self) -> None:
        sbom = self.root / "source-sbom" / "NexaMachine.spdx.json"
        sbom.write_text("{}")
        with self.assertRaisesRegex(VERIFIER.IntegrityError, "SHA-256 mismatch"):
            VERIFIER.verify_tree(self.root, COMMIT)

    def test_invalid_spdx_document_is_rejected(self) -> None:
        sbom = self.root / "source-sbom" / "NexaMachine.spdx.json"
        sbom.write_text(json.dumps({"spdxVersion": "SPDX-3.0"}))
        write_manifest(sbom.parent, ["NexaMachine.spdx.json", "NexaMachine.grype.json", "NexaMachine.licenses.json"])
        with self.assertRaisesRegex(VERIFIER.IntegrityError, "Invalid source SPDX SBOM"):
            VERIFIER.verify_tree(self.root, COMMIT)

    def test_invalid_grype_report_is_rejected(self) -> None:
        report = self.root / "source-sbom" / "NexaMachine.grype.json"
        report.write_text(json.dumps({"matches": "not-an-array"}))
        write_manifest(report.parent, ["NexaMachine.spdx.json", "NexaMachine.grype.json", "NexaMachine.licenses.json"])
        with self.assertRaisesRegex(VERIFIER.IntegrityError, "Invalid Grype report"):
            VERIFIER.verify_tree(self.root, COMMIT)

    def test_license_inventory_package_count_mismatch_is_rejected(self) -> None:
        inventory = self.root / "source-sbom" / "NexaMachine.licenses.json"
        data = json.loads(inventory.read_text(encoding="utf-8"))
        data["packageCount"] = 2
        inventory.write_text(json.dumps(data), encoding="utf-8")
        write_manifest(inventory.parent, ["NexaMachine.spdx.json", "NexaMachine.grype.json", "NexaMachine.licenses.json"])
        with self.assertRaisesRegex(VERIFIER.IntegrityError, "Invalid package license inventory"):
            VERIFIER.verify_tree(self.root, COMMIT)


if __name__ == "__main__":
    unittest.main(verbosity=2)
