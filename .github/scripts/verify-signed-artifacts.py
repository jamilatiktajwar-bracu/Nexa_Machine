#!/usr/bin/env python3
"""Verify downloaded signed Android and iOS release artifacts."""

from __future__ import annotations

import hashlib
import re
import sys
import zipfile
from pathlib import Path


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def verify(directory: Path, expected_files: set[str]) -> None
    manifest = directory / "SHA256SUMS"
    if not manifest.is_file():
        raise ValueError(f"Missing checksum manifest: {manifest}")
    entries: dict[str, str] = {}
    for line_number, line in enumerate(
        manifest.read_text(encoding="utf-8-sig").splitlines(), start=1
    ):
        if not line.strip():
            continue
        parts = line.split("  ", 1)
        if len(parts) != 2 or not re.fullmatch(r"[0-9a-fA-F]{64}", parts[0]):
            raise ValueError(f"Malformed checksum entry at {manifest}:{line_number}")
        name = parts[1]
        if Path(name).name != name or name in entries:
            raise ValueError(f"Unsafe or duplicate artifact name: {name}")
        entries[name] = parts[0].lower()
    if set(entries) != expected_files:
        raise ValueError(
            f"{directory.name}: expected {sorted(expected_files)}, got {sorted(entries)}"
        )
    for name, expected_digest in entries.items():
        path = directory / name
        if not path.is_file():
            raise ValueError(f"Missing signed artifact: {path}")
        digest = sha256_file(path)
        if digest != expected_digest:
            raise ValueError(f"SHA-256 mismatch after download: {path}")
        try:
            with zipfile.ZipFile(path) as archive:
                member = archive.testzip()
                if member is not None:
                    raise ValueError(f"Corrupt ZIP member {member} in {path}")
                names = archive.namelist()
        except (OSError, zipfile.BadZipFile) as exc:
            raise ValueError(f"Invalid ZIP archive {path}: {exc}") from exc
        if name == "app-release.apk" and "AndroidManifest.xml" not in names:
            raise ValueError("Signed APK has no AndroidManifest.xml")
        if name == "app-release.aab" and not any(
            item.endswith("manifest/AndroidManifest.xml") for item in names
        ):
            raise ValueError("Signed AAB has no base manifest")
        if name == "NexaMachine.xcarchive.zip":
            if not any(item.endswith("NexaMachine.app/Info.plist") for item in names):
                raise ValueError("Signed iOS archive has no application Info.plist")
            signature = directory / "ios-signature.txt"
            if not signature.is_file() or "TeamIdentifier=" not in signature.read_text(
                encoding="utf-8", errors="replace"
            ):
                raise ValueError("Signed iOS archive is missing Team ID evidence")
    print(f"PASS: {directory.name} post-upload integrity ({len(entries)} files)")


def main() -> int:
    root = Path("artifacts")
    try:
        verify(root / "android", {"app-release.apk", "app-release.aab"})
        verify(root / "ios", {"NexaMachine.xcarchive.zip"})
    except ValueError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
