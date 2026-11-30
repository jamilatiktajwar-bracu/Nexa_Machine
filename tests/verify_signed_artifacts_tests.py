#!/usr/bin/env python3
"""Unit tests for downloaded signed-mobile artifact validation."""

from __future__ import annotations

import hashlib
import importlib.util
import tempfile
import unittest
import zipfile
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[1] / ".github/scripts/verify-signed-artifacts.py"
SPEC = importlib.util.spec_from_file_location("nexa_signed_verifier", SCRIPT)
assert SPEC is not None and SPEC.loader is not None
VERIFIER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(VERIFIER)


def write_zip(path: Path, members: dict[str, bytes]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        for name, payload in members.items():
            archive.writestr(name, payload)


def write_manifest(directory: Path, files: list[str]) -> None:
    rows = [
        f"{hashlib.sha256((directory / name).read_bytes()).hexdigest()}  {name}"
        for name in files
    ]
    (directory / "SHA256SUMS").write_text("\n".join(rows) + "\n", encoding="utf-8")


class SignedArtifactVerifierTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        android = self.root / "android"
        write_zip(android / "app-release.apk", {"AndroidManifest.xml": b"manifest"})
        write_zip(
            android / "app-release.aab",
            {"base/manifest/AndroidManifest.xml": b"manifest"},
        )
        write_manifest(android, ["app-release.apk", "app-release.aab"])

        ios = self.root / "ios"
        write_zip(
            ios / "NexaMachine.xcarchive.zip",
            {"NexaMachine.xcarchive/Products/Applications/NexaMachine.app/Info.plist": b"plist"},
        )
        (ios / "ios-signature.txt").write_text(
            "Identifier=org.nexa.machine\nTeamIdentifier=ABCDE12345\n",
            encoding="utf-8",
        )
        write_manifest(ios, ["NexaMachine.xcarchive.zip", "ios-signature.txt"])

    def tearDown(self) -> None:
        self.temp.cleanup()

    def test_signed_mobile_artifacts_pass(self) -> None:
        VERIFIER.verify(self.root / "android", {"app-release.apk", "app-release.aab"})
        VERIFIER.verify(self.root / "ios", {"NexaMachine.xcarchive.zip", "ios-signature.txt"})

    def test_download_corruption_is_rejected(self) -> None:
        apk = self.root / "android" / "app-release.apk"
        apk.write_bytes(apk.read_bytes() + b"tamper")
        with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
            VERIFIER.verify(self.root / "android", {"app-release.apk", "app-release.aab"})

    def test_missing_team_identity_evidence_is_rejected(self) -> None:
        signature = self.root / "ios" / "ios-signature.txt"
        signature.write_text("Identifier=org.nexa.machine\n", encoding="utf-8")
        write_manifest(self.root / "ios", ["NexaMachine.xcarchive.zip", "ios-signature.txt"])
        with self.assertRaisesRegex(ValueError, "Team ID evidence"):
            VERIFIER.verify(self.root / "ios", {"NexaMachine.xcarchive.zip", "ios-signature.txt"})

    def test_incomplete_manifest_is_rejected(self) -> None:
        write_manifest(self.root / "android", ["app-release.apk"])
        with self.assertRaisesRegex(ValueError, "expected"):
            VERIFIER.verify(self.root / "android", {"app-release.apk", "app-release.aab"})


if __name__ == "__main__":
    unittest.main(verbosity=2)
